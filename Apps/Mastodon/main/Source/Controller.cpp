#include "App.h"
#include "Pkce.h"
#include "Random.h"
#include "Text.h"

#include <app/event.h>
#include <lvgl/lvgl.h>
#include <lvgl_window_manager/dialog.h>

#include <algorithm>
#include <cctype>

namespace mastodon {
namespace {

/** Older posts aren't loaded past this, to bound the memory */
constexpr size_t MAX_TIMELINE = 60;

bool signedIn(const App* app) {
    return !app->credentials.token.empty();
}

bool isTimeline(Operation operation) {
    return operation == Operation::Home || operation == Operation::Public;
}

void setNotice(App* app, std::string text, bool error) {
    app->notice = std::move(text);
    app->noticeError = error;
}

void clearNotice(App* app) {
    app->notice.clear();
    app->noticeError = false;
}

/** "Mastodon.Social/" and "https://mastodon.social" both become "https://mastodon.social" */
bool normalizeServer(const std::string& input, std::string& origin) {
    std::string text = input;
    text.erase(std::remove_if(text.begin(), text.end(), [](unsigned char c) { return std::isspace(c); }), text.end());
    if (text.find("://") == std::string::npos) text = "https://" + text;
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return std::tolower(c); });
    return serverOrigin(text, origin);
}

Job timelineJob(const App* app, const std::string& cursor) {
    Job job;
    job.operation = app->feed == Feed::Home && signedIn(app) ? Operation::Home : Operation::Public;
    job.credentials = app->credentials;
    job.cursor = cursor;
    return job;
}

bool timelinePending(const App* app) {
    if (app->busy && isTimeline(app->busyOperation)) return true;
    return std::any_of(app->queue.begin(), app->queue.end(), [](const Job& job) { return isTimeline(job.operation); });
}

void dropQueuedTimelines(App* app) {
    app->queue.erase(std::remove_if(app->queue.begin(), app->queue.end(),
                                    [](const Job& job) { return isTimeline(job.operation); }),
                     app->queue.end());
}

void clearDraft(App* app) {
    app->draftText.clear();
    app->draftSpoiler.clear();
    app->replyToId.clear();
    app->replyToAccount.clear();
    app->draftVisibility.clear();
    app->draftKey.clear();
    app->draftKeyFor.clear();
}

/** What the draft says, so that an edit after sending is told apart from the text that was sent */
std::string draftFingerprint(const App* app) {
    return app->draftText + '\x1f' + app->draftSpoiler + '\x1f' + app->replyToId;
}

/** Actions that send requests with the token, which are not started once sign-out was confirmed */
bool usesToken(ActionType type) {
    switch (type) {
        case ActionType::Refresh:
        case ActionType::LoadMore:
        case ActionType::SwitchFeed:
        case ActionType::Favourite:
        case ActionType::Boost:
        case ActionType::Send:
            return true;
        default:
            return false;
    }
}

/** What handling an action needs done outside of the LVGL lock */
struct Effects {
    /** Cancel the running request */
    bool cancel = false;
    bool stopCallback = false;
    /** Start the callback server and register the app for a sign-in */
    bool startSignIn = false;
    /** Remove the saved sign-in from the device */
    bool removeStored = false;
};

/** Leaves the callback server running: the caller stops it, without the LVGL lock */
void forgetSignIn(App* app) {
    app->pending = {};
    app->verifier.clear();
    app->challenge.clear();
    app->oauthState.clear();
    app->redirectUri.clear();
    app->codeReason.clear();
    app->authUrl.clear();
    app->codeInput.clear();
    app->verifyPurpose = VerifyPurpose::None;
}

/** Continues with the authorization code typed in. The callback server must be stopped by the caller. */
void useCode(App* app, std::string reason) {
    app->redirectUri.clear();
    app->codeReason = std::move(reason);
    if (!app->pending.clientId.empty() && !app->challenge.empty()) {
        app->authUrl = authorizationUrl(app->pending, app->challenge, "", app->oauthState);
    }
}

void queueRegister(App* app, const std::string& redirectUri, const std::string& state) {
    app->oauthState = state;
    app->redirectUri = redirectUri;
    app->codeReason = redirectUri.empty() ? "This device isn't connected to Wi-Fi with an address that a phone could "
                                            "reach, so type the code instead."
                                          : "";
    Job job;
    job.operation = Operation::Register;
    job.credentials = app->pending;
    job.redirectUri = redirectUri;
    app->queue.push_back(std::move(job));
}

/** Starts the next request. Requires the LVGL lock, but doesn't wait. */
void pump(App* app) {
    while (!app->busy && !app->queue.empty()) {
        Job job = std::move(app->queue.front());
        app->queue.pop_front();
        const Operation operation = job.operation;
        app->runningCursor = job.cursor;
        app->runningStatusId = job.statusId;
        app->runningUndo = job.undo;
        if (app->worker.start(std::move(job))) {
            app->busy = true;
            app->busyOperation = operation;
        } else {
            setNotice(app, "Out of memory: could not start the request", true);
        }
    }
}

void onSignOutResult(int32_t button, void* userData) {
    auto* app = static_cast<App*>(userData);
    lvgl_lock();
    app->dialogOpen = false;
    if (button == 1) {
        pushAction(app, ActionType::SignOut);
    } else if (app->renderPending) {
        render(app);
    }
    lvgl_unlock();
}

/** @return whether to start the callback server and register */
bool startSignIn(App* app) {
    std::string origin;
    if (!normalizeServer(app->serverInput, origin)) {
        setNotice(app, "Enter the address of a Mastodon server, like mastodon.social", true);
        return false;
    }
    if (app->busy || !app->queue.empty()) {
        setNotice(app, "Wait for the current request to finish", true);
        return false;
    }
    app->serverInput = host(origin);
    forgetSignIn(app);
    app->pending.origin = origin;
    clearNotice(app);
    return true;
}

void browsePublic(App* app) {
    std::string origin;
    if (!normalizeServer(app->serverInput, origin)) {
        setNotice(app, "Enter the address of a Mastodon server, like mastodon.social", true);
        return;
    }
    app->serverInput = host(origin);
    app->credentials = {};
    app->credentials.origin = origin;
    app->account = {};
    app->feed = Feed::Public;
    app->statuses.clear();
    app->moreAvailable = false;
    app->reachedLimit = false;
    app->focusedRow = 0;
    app->view = View::Timeline;
    clearNotice(app);
    dropQueuedTimelines(app);
    app->queue.push_back(timelineJob(app, ""));
}

void submitCode(App* app) {
    std::string code = app->codeInput;
    code.erase(std::remove_if(code.begin(), code.end(), [](unsigned char c) { return std::isspace(c); }), code.end());
    if (code.empty()) {
        setNotice(app, "Enter the authorization code", true);
        return;
    }
    if (app->busy) return;
    Job job;
    job.operation = Operation::Exchange;
    job.credentials = app->pending;
    job.verifier = app->verifier;
    job.code = code;
    job.redirectUri = app->redirectUri;
    app->queue.push_back(std::move(job));
    clearNotice(app);
}

void startPost(App* app) {
    if (app->busy && app->busyOperation == Operation::Post) return;
    if (app->draftText.find_first_not_of(" \t\r\n") == std::string::npos) {
        setNotice(app, "Write something first", true);
        return;
    }
    // The same draft is sent with the same key, so that a server that received it already ignores it.
    // An edited draft is a new post.
    const std::string fingerprint = draftFingerprint(app);
    if (app->draftKey.empty() || app->draftKeyFor != fingerprint) {
        app->draftKey = randomKey();
        app->draftKeyFor = fingerprint;
        if (app->draftKey.empty()) {
            setNotice(app, "No secure random source: the post was not sent", true);
            return;
        }
    }
    Job job;
    job.operation = Operation::Post;
    job.credentials = app->credentials;
    job.text = app->draftText;
    job.spoiler = app->draftSpoiler;
    job.statusId = app->replyToId;
    job.visibility = app->replyToId.empty() ? "" : app->draftVisibility;
    job.idempotencyKey = app->draftKey;
    app->queue.push_back(std::move(job));
    clearNotice(app);
}

void startReply(App* app) {
    if (app->selected >= app->statuses.size()) return;
    const auto& status = app->statuses[app->selected];
    if (app->replyToId != status.id) {
        clearDraft(app);
        app->replyToId = status.id;
        app->replyToAccount = status.account;
        app->draftText = replyPrefix(status, app->account.acct);
        app->draftSpoiler = status.spoiler;
        app->draftVisibility = replyVisibility(app->account.privacy, status.visibility);
    }
    app->composeReturn = View::Detail;
    app->view = View::Compose;
    clearNotice(app);
}

void startInteraction(App* app, Operation operation) {
    if (app->selected >= app->statuses.size() || !signedIn(app)) return;
    const auto& status = app->statuses[app->selected];
    Job job;
    job.operation = operation;
    job.credentials = app->credentials;
    job.statusId = status.id;
    job.undo = operation == Operation::Favourite ? status.favourited : status.reblogged;
    app->queue.push_back(std::move(job));
    clearNotice(app);
}

Effects goBack(App* app) {
    Effects effects;
    clearNotice(app);
    switch (app->view) {
        case View::SignIn:
            // Back to the posts that were browsed, if any
            if (!app->credentials.origin.empty()) {
                app->view = View::Timeline;
                effects.cancel = app->busy && app->busyOperation == Operation::Register;
                effects.stopCallback = true;
                app->queue.erase(std::remove_if(app->queue.begin(), app->queue.end(),
                                                [](const Job& job) { return job.operation == Operation::Register; }),
                                 app->queue.end());
                forgetSignIn(app);
                return effects;
            }
            app_event_emit_close(app->appInstanceId);
            return effects;
        case View::Timeline:
            app_event_emit_close(app->appInstanceId);
            return effects;
        case View::Authorize:
            effects.cancel = app->busy && (app->busyOperation == Operation::Exchange ||
                                           (app->busyOperation == Operation::Verify &&
                                            app->verifyPurpose == VerifyPurpose::SignIn));
            effects.stopCallback = true;
            app->queue.clear();
            forgetSignIn(app);
            app->view = View::SignIn;
            return effects;
        case View::Detail:
            app->view = View::Timeline;
            return effects;
        case View::Compose:
            // The draft stays for later
            app->view = app->composeReturn == View::Detail && app->selected < app->statuses.size() ? View::Detail
                                                                                                    : View::Timeline;
            return effects;
    }
    return effects;
}

Effects apply(App* app, const Action& action, bool& changed) {
    changed = true;
    Effects effects;
    if (app->signingOut && usesToken(action.type)) {
        setNotice(app, "Wait for the sign-out to finish", true);
        changed = false;
        return effects;
    }
    switch (action.type) {
        case ActionType::Back:
            return goBack(app);
        case ActionType::StartSignIn:
            effects.startSignIn = startSignIn(app);
            effects.stopCallback = effects.startSignIn;
            changed = false;
            break;
        case ActionType::UseCode:
            if (app->view != View::Authorize || app->redirectUri.empty()) break;
            useCode(app, "");
            effects.stopCallback = true;
            clearNotice(app);
            break;
        case ActionType::BrowsePublic:
            browsePublic(app);
            break;
        case ActionType::SubmitCode:
            submitCode(app);
            break;
        case ActionType::ShowSignIn:
            app->serverInput = host(app->credentials.origin);
            app->view = View::SignIn;
            clearNotice(app);
            break;
        case ActionType::Refresh:
            clearNotice(app);
            if (!timelinePending(app)) app->queue.push_back(timelineJob(app, ""));
            changed = false;
            break;
        case ActionType::LoadMore:
            if (!timelinePending(app) && app->moreAvailable && !app->reachedLimit && !app->olderCursor.empty()) {
                app->queue.push_back(timelineJob(app, app->olderCursor));
            }
            changed = false;
            break;
        case ActionType::SwitchFeed: {
            if (!signedIn(app)) break;
            app->feed = app->feed == Feed::Home ? Feed::Public : Feed::Home;
            app->statuses.clear();
            app->moreAvailable = false;
            app->reachedLimit = false;
            app->focusedRow = 0;
            clearNotice(app);
            dropQueuedTimelines(app);
            app->queue.push_back(timelineJob(app, ""));
            effects.cancel = app->busy && isTimeline(app->busyOperation);
            break;
        }
        case ActionType::Open: {
            // The post is found by its id: the list may have changed since the row was tapped
            size_t index = app->statuses.size();
            for (size_t i = 0; i < app->statuses.size(); ++i) {
                if (app->statuses[i].cursorId == action.id) {
                    index = i;
                    break;
                }
            }
            if (index == app->statuses.size()) break;
            app->selected = index;
            app->focusedRow = static_cast<int32_t>(index);
            app->revealed = false;
            app->view = View::Detail;
            clearNotice(app);
            break;
        }
        case ActionType::Reveal:
            app->revealed = !app->revealed;
            break;
        case ActionType::NewPost:
            if (!signedIn(app)) break;
            // A draft of a reply doesn't become a new post
            if (!app->replyToId.empty()) clearDraft(app);
            app->composeReturn = View::Timeline;
            app->view = View::Compose;
            clearNotice(app);
            break;
        case ActionType::Reply:
            if (signedIn(app)) startReply(app);
            break;
        case ActionType::Favourite:
            startInteraction(app, Operation::Favourite);
            changed = false;
            break;
        case ActionType::Boost:
            startInteraction(app, Operation::Boost);
            changed = false;
            break;
        case ActionType::Send:
            startPost(app);
            changed = false;
            break;
        case ActionType::AskSignOut: {
            changed = false;
            if (app->dialogOpen || !signedIn(app)) break;
            const std::string message = "Sign out @" + (app->account.acct.empty() ? std::string("you") : app->account.acct) +
                                        " on " + host(app->credentials.origin) +
                                        "? The token is revoked on the server and removed from this device. "
                                        "Any unsent draft is discarded.";
            const char* const buttons[] = { "Cancel", "Sign out" };
            app->dialogOpen = window_manager_alert_dialog(app->appInstanceId, "Sign out", message.c_str(), buttons, 2,
                                                          onSignOutResult, app) == ERROR_NONE;
            break;
        }
        case ActionType::SignOut: {
            if (!signedIn(app)) break;
            if (std::any_of(app->queue.begin(), app->queue.end(),
                            [](const Job& job) { return job.operation == Operation::Revoke; }) ||
                (app->busy && app->busyOperation == Operation::Revoke)) break;
            // Nothing else is sent with the token once sign-out started, except a post that is already underway
            app->queue.clear();
            Job job;
            job.operation = Operation::Revoke;
            job.credentials = app->credentials;
            app->queue.push_back(std::move(job));
            clearNotice(app);
            // Removed now rather than after the revocation, which an app close can interrupt
            app->signingOut = true;
            effects.removeStored = true;
            changed = false;
            effects.cancel = app->busy && app->busyOperation != Operation::Post;
            break;
        }
    }
    return effects;
}

void finishSignOut(App* app, const ApiResult& result, bool removed) {
    app->credentials = {};
    app->account = {};
    app->unsaved = false;
    app->signingOut = false;
    app->statuses.clear();
    app->moreAvailable = false;
    app->reachedLimit = false;
    app->focusedRow = 0;
    clearDraft(app);
    app->feed = Feed::Home;
    app->view = View::SignIn;
    if (!removed) {
        setNotice(app, "Signed out, but the saved token could not be deleted from this device", true);
    } else if (!result.error.empty()) {
        setNotice(app, "Signed out on this device, but the server did not confirm that the token was revoked (" +
                           result.error + "). Revoke \"" + CLIENT_NAME + "\" in your account's settings.", true);
    } else {
        setNotice(app, "Signed out", false);
    }
}

void applyTimeline(App* app, ApiResult& result, bool& changed) {
    changed = false;
    // A page of another server is old: the server was changed while it was loading
    if (result.credentials.origin != app->credentials.origin) return;
    changed = app->view == View::Timeline;
    if (!result.error.empty()) {
        setNotice(app, result.error, true);
        return;
    }
    const Feed resultFeed = result.operation == Operation::Home ? Feed::Home : Feed::Public;
    if (resultFeed != app->feed && signedIn(app)) return;
    if (app->runningCursor.empty()) {
        app->statuses = std::move(result.statuses);
        app->focusedRow = 0;
        app->reachedLimit = false;
        // Indexes of the previous list don't apply anymore
        if (app->view == View::Detail) {
            app->view = View::Timeline;
            changed = true;
        }
    } else {
        for (auto& status : result.statuses) {
            const bool known = std::any_of(app->statuses.begin(), app->statuses.end(),
                                           [&](const Status& other) { return other.cursorId == status.cursorId; });
            if (!known) app->statuses.push_back(std::move(status));
        }
    }
    // An empty page is the end of the timeline. Pages of hidden posts are not: their statuses are not shown.
    app->moreAvailable = result.received > 0;
    app->olderCursor = app->moreAvailable ? result.nextCursor : std::string();
    if (app->statuses.size() >= MAX_TIMELINE) {
        app->statuses.resize(MAX_TIMELINE);
        app->reachedLimit = true;
    }
}

}

void startApp(App* app) {
    Credentials saved;
    switch (loadCredentials(saved)) {
        case LoadResult::Loaded: {
            app->credentials = saved;
            app->serverInput = host(saved.origin);
            app->view = View::Timeline;
            app->feed = Feed::Home;
            app->verifyPurpose = VerifyPurpose::Startup;
            Job verify;
            verify.operation = Operation::Verify;
            verify.credentials = saved;
            app->queue.push_back(std::move(verify));
            app->queue.push_back(timelineJob(app, ""));
            break;
        }
        case LoadResult::Error:
            setNotice(app, "The saved sign-in could not be read. Sign in again.", true);
            break;
        case LoadResult::Missing:
            break;
    }
    lvgl_lock();
    pump(app);
    render(app);
    lvgl_unlock();
}

void handleActions(App* app) {
    lvgl_lock();
    tt::std::vector<Action> actions;
    actions.swap(app->actions);
    lvgl_unlock();

    for (const auto& action : actions) {
        lvgl_lock();
        readInputs(app);
        bool changed = false;
        const Effects effects = apply(app, action, changed);
        lvgl_unlock();

        // These wait for tasks, so without the LVGL lock
        if (effects.cancel) app->worker.cancel();
        if (effects.stopCallback) app->callback.stop();
        if (effects.removeStored) app->storageRemoved = removeCredentials();
        std::string state;
        std::string redirectUri;
        if (effects.startSignIn) {
            state = randomKey();
            if (!state.empty() && !app->callback.start(app->eventGroup, app->callbackBit, state, redirectUri)) {
                redirectUri.clear();
            }
        }

        lvgl_lock();
        if (effects.cancel) app->busy = false;
        if (effects.startSignIn) queueRegister(app, redirectUri, state);
        pump(app);
        if (changed) {
            render(app);
        } else {
            updateNotice(app);
        }
        lvgl_unlock();
    }
}

void handleResult(App* app) {
    if (!app->worker.isDone()) return;
    ApiResult result = app->worker.finish();

    // Storage is written before the LVGL lock is taken
    bool saved = false;
    const bool signInVerified = result.operation == Operation::Verify && result.error.empty() &&
                                app->verifyPurpose == VerifyPurpose::SignIn;
    if (signInVerified) saved = saveCredentials(result.credentials);
    // A server that doesn't accept the local callback as a redirect URI: register again for the code alone
    const bool registerForCode = result.operation == Operation::Register && result.httpStatus == 422 &&
                                 !app->redirectUri.empty();
    // A failed registration ends the attempt, and so does the authorization from the browser being used up
    const bool registerFailed = result.operation == Operation::Register && !result.error.empty();
    const bool exchangeFailed = result.operation == Operation::Exchange && !result.error.empty();
    if (registerFailed || exchangeFailed) app->callback.stop();

    lvgl_lock();
    readInputs(app);
    app->busy = false;
    bool changed = false;
    switch (result.operation) {
        case Operation::Register:
            if (registerForCode && app->view == View::SignIn) {
                queueRegister(app, "", app->oauthState);
                app->codeReason = "This server doesn't allow signing in over the local network, so type the code "
                                  "instead.";
                break;
            }
            if (!result.error.empty()) {
                setNotice(app, result.error, true);
                break;
            }
            {
                uint8_t random[32];
                if (!secureRandom(random, sizeof(random))) {
                    setNotice(app, "No secure random source: can't sign in", true);
                    break;
                }
                makePkce(random, app->verifier, app->challenge);
                std::fill(std::begin(random), std::end(random), 0);
                app->pending = result.credentials;
                app->authUrl = authorizationUrl(app->pending, app->challenge, app->redirectUri, app->oauthState);
                app->codeInput.clear();
                clearNotice(app);
                if (app->view == View::SignIn) {
                    app->view = View::Authorize;
                    changed = true;
                }
            }
            break;
        case Operation::Exchange:
            if (!result.error.empty()) {
                if (!app->redirectUri.empty()) {
                    useCode(app, "");
                    setNotice(app, "Signing in failed (" + result.error +
                                       "). Scan the code again and type the code that the server shows.", true);
                    changed = app->view == View::Authorize;
                } else {
                    setNotice(app, result.error, true);
                }
                break;
            }
            {
                app->pending = result.credentials;
                app->verifyPurpose = VerifyPurpose::SignIn;
                Job verify;
                verify.operation = Operation::Verify;
                verify.credentials = app->pending;
                app->queue.push_front(std::move(verify));
            }
            break;
        case Operation::Verify:
            if (app->verifyPurpose == VerifyPurpose::SignIn) {
                if (!result.error.empty()) {
                    app->pending.token.clear();
                    // The code was used up by the exchange, and the local callback has stopped: type a new code
                    if (!app->redirectUri.empty()) {
                        useCode(app, "");
                        setNotice(app, "The account could not be checked (" + result.error +
                                           "). Scan the code again and type the code that the server shows.", true);
                        changed = app->view == View::Authorize;
                    } else {
                        setNotice(app, "The account could not be checked: " + result.error, true);
                    }
                    break;
                }
                app->credentials = result.credentials;
                app->account = result.account;
                app->unsaved = !saved;
                forgetSignIn(app);
                clearDraft(app);
                app->feed = Feed::Home;
                app->statuses.clear();
                app->moreAvailable = false;
                app->reachedLimit = false;
                app->focusedRow = 0;
                app->view = View::Timeline;
                changed = true;
                if (saved) {
                    setNotice(app, "Signed in as @" + app->account.acct, false);
                } else {
                    setNotice(app, "Signed in as @" + app->account.acct +
                                       ", but the sign-in could not be saved: sign in again next time", true);
                }
                dropQueuedTimelines(app);
                app->queue.push_back(timelineJob(app, ""));
            } else if (result.error.empty()) {
                app->account = result.account;
            } else {
                setNotice(app, "The account could not be checked: " + result.error, true);
            }
            app->verifyPurpose = VerifyPurpose::None;
            break;
        case Operation::Public:
        case Operation::Home:
            applyTimeline(app, result, changed);
            break;
        case Operation::Post:
            if (result.error.empty()) {
                // A draft edited while the post was sent is not the post that was sent: it stays open
                const bool revised = draftFingerprint(app) != app->draftKeyFor;
                setNotice(app, revised ? "Posted the earlier version. Your newer edits are still open." : "Posted",
                          false);
                if (!revised) {
                    const bool composing = app->view == View::Compose;
                    clearDraft(app);
                    if (composing) {
                        app->view = app->composeReturn == View::Detail && app->selected < app->statuses.size()
                                        ? View::Detail : View::Timeline;
                        changed = true;
                    }
                }
            } else if (result.uncertain) {
                setNotice(app, "The post may have been published (" + result.error +
                                   "). Check your profile before you send it again.", true);
            } else {
                setNotice(app, "Not posted: " + result.error, true);
            }
            break;
        case Operation::Favourite:
        case Operation::Boost:
            if (!result.error.empty()) {
                setNotice(app, result.error, true);
                break;
            }
            for (auto& status : app->statuses) {
                if (status.id != app->runningStatusId) continue;
                if (result.operation == Operation::Favourite) status.favourited = !app->runningUndo;
                else status.reblogged = !app->runningUndo;
            }
            changed = app->view == View::Detail || app->view == View::Timeline;
            break;
        case Operation::Revoke:
            finishSignOut(app, result, app->storageRemoved);
            changed = true;
            break;
    }
    pump(app);
    if (changed) {
        render(app);
    } else {
        updateNotice(app);
    }
    lvgl_unlock();
}

void handleCallback(App* app) {
    CallbackResult callback;
    if (!app->callback.take(callback)) return;
    // One redirect per sign-in: nothing more is listened for. Waits for the answer to the browser, without the lock.
    app->callback.stop();

    lvgl_lock();
    bool changed = false;
    if (app->view == View::Authorize && !app->redirectUri.empty() && !app->verifier.empty()) {
        if (!callback.error.empty()) {
            useCode(app, "");
            setNotice(app, "Access wasn't allowed (" + callback.error + "). Scan the code to try again.", true);
            changed = true;
        } else if (!app->busy) {
            Job job;
            job.operation = Operation::Exchange;
            job.credentials = app->pending;
            job.verifier = app->verifier;
            job.code = std::move(callback.code);
            job.redirectUri = app->redirectUri;
            app->queue.push_back(std::move(job));
            clearNotice(app);
            changed = true;
        }
    }
    pump(app);
    if (changed) {
        render(app);
    } else {
        updateNotice(app);
    }
    lvgl_unlock();
}

}
