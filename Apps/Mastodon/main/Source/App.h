#pragma once

#include "Api.h"
#include "Callback.h"
#include "Worker.h"

#include <app/instance.h>
#include <lvgl.h>
#include <tactility/Memory.hpp>
#include <tactility/concurrent/task_event_group.h>
#include <tactility/std/deque.hpp>
#include <tactility/std/string.hpp>
#include <tactility/std/vector.hpp>

#include <string>

namespace mastodon {

enum class View { SignIn, Authorize, Timeline, Detail, Compose, Settings, Search, Profile };
enum class Feed { Home, Public };
/** A view that Back returns to, with the post and the account that were open in it */
struct NavEntry {
    View view = View::Timeline;
    Status opened;
    bool revealed = false;
    tt::std::string profileId;
};

/** The lists that show posts. The detail view opens a copy of a post, found in one of them by its id. */
enum class StatusList { Timeline, Pinned, Profile, Search };

enum class ActionType {
    Back, StartSignIn, BrowsePublic, SubmitCode, Refresh, LoadMore, SwitchFeed, Open, Reveal,
    NewPost, Reply, Favourite, Boost, Send, ShowSettings, AskSignOut, SignOut, ShowSignIn, UseCode,
    ShowSearch, RunSearch, OpenProfile, ShowOwnProfile, Follow, Unfollow, Mute, Unmute, AskBlock, Block, Unblock,
    Vote, SubmitVote, Pin, Unpin
};

struct Action {
    ActionType type;
    int32_t value = 0;
    /** Open: the list of the post as StatusList, and the id of the post, so that it is found again when the list
     *  changed meanwhile. OpenProfile: the account id. Vote: the option index in value. */
    std::string id;
};

/** What to do when the worker returns a verified account */
enum class VerifyPurpose { None, SignIn, Startup };

/**
 * The state outlives the widgets, which are built from it again whenever the window is.
 * Everything is guarded by the LVGL lock, except the worker and the queue, which belong to the app task.
 * Widgets only push actions, which the app task handles, so that no widget is deleted from its own event and
 * no request is started or waited for with the LVGL lock held.
 */
struct App {
    AppInstanceId appInstanceId = 0;
    TaskEventGroup* eventGroup = nullptr;
    uint32_t actionBit = 0;
    tt::std::vector<Action> actions;

    Worker worker;
    /** Receives the browser's redirect after authorization. Belongs to the app task. */
    CallbackServer callback;
    uint32_t callbackBit = 0;
    /** Requests that wait for the worker */
    tt::std::deque<Job> queue;
    /** The operation of the running request, for the "Loading" text */
    bool busy = false;
    Operation busyOperation = Operation::Public;
    /** What the running request is about, to apply its result */
    std::string runningCursor;
    std::string runningStatusId;
    bool runningUndo = false;

    View view = View::SignIn;
    /** Shown below the toolbar until the next navigation */
    std::string notice;
    bool noticeError = false;
    bool dialogOpen = false;
    /** The view changed while a dialog was shown, which would have taken the new widgets into its focus group */
    bool renderPending = false;

    // Account. A token is only present when signed in; browsing without one only has an origin.
    Credentials credentials;
    Account account;
    VerifyPurpose verifyPurpose = VerifyPurpose::None;
    /** The token could not be saved, so the sign-in only lasts until the app closes */
    bool unsaved = false;
    /** Sign-out was confirmed and its revocation is pending: nothing else is sent with the token */
    bool signingOut = false;
    /** Whether the saved sign-in was removed from the device when sign-out was confirmed */
    bool storageRemoved = false;

    // Sign-in in progress
    std::string serverInput;
    Credentials pending;
    std::string verifier;
    std::string challenge;
    /** Ties the browser's redirect to this sign-in */
    std::string oauthState;
    /** The local callback while the redirect is awaited, empty when the code is typed */
    std::string redirectUri;
    /** Why the code has to be typed, shown with the code field */
    std::string codeReason;
    std::string authUrl;
    std::string codeInput;

    // Timeline
    Feed feed = Feed::Home;
    tt::std::vector<Status> statuses;
    bool moreAvailable = false;
    /** The max_id of the next older page, which can differ from the last visible post when filters hid it */
    std::string olderCursor;
    bool reachedLimit = false;
    /** The row that gets the focus when the timeline is built again */
    int32_t focusedRow = 0;

    // Views that were left, the newest last: back goes to the newest
    tt::std::vector<NavEntry> history;

    // Detail. The post is a copy, as it can come from a profile or a search.
    Status opened;
    bool revealed = false;
    /** The options of the poll that are selected to vote for, as bits of their indexes */
    uint32_t voteSelection = 0;
    /** The option that was toggled last, which keeps the focus when the view is built again */
    int32_t voteFocus = -1;

    // Search
    std::string searchInput;
    SearchResult search;
    /** A search finished for the current results, so that "nothing found" can be shown */
    bool searched = false;

    // Profile of an account, empty when none is open
    std::string profileId;
    Profile profile;
    /** Whether the profile arrived, so that the view doesn't show a placeholder as the profile */
    bool profileLoaded = false;
    Relationship relationship;
    tt::std::vector<Status> pinnedStatuses;
    tt::std::vector<Status> profileStatuses;
    bool profileMoreAvailable = false;
    std::string profileOlderCursor;

    // Compose. The draft stays until the server confirmed the post.
    std::string draftText;
    std::string draftSpoiler;
    std::string replyToId;
    std::string replyToAccount;
    std::string draftVisibility;
    /** Sent as Idempotency-Key, so that the server ignores a repeat of the same post */
    std::string draftKey;
    /** The text that draftKey was used for: a changed draft needs a new key */
    std::string draftKeyFor;
    View composeReturn = View::Timeline;

    // Widgets, nulled when destroyed
    lv_obj_t* container = nullptr;
    lv_obj_t* noticeLabel = nullptr;
    lv_obj_t* serverField = nullptr;
    lv_obj_t* codeField = nullptr;
    lv_obj_t* textField = nullptr;
    lv_obj_t* spoilerField = nullptr;
    lv_obj_t* counter = nullptr;
    lv_obj_t* searchField = nullptr;
};

/** Owns an App allocated with tt::newObject() */
struct AppDeleter {
    void operator()(App* app) const { tt::deleteObject(app); }
};

/** Requires the LVGL lock */
void pushAction(App* app, ActionType type, int32_t value = 0, std::string id = {});
/** The list of posts that a StatusList names */
tt::std::vector<Status>& statusList(App* app, StatusList list);
/** Builds the current view. Requires the LVGL lock. */
void render(App* app);
/** Updates the notice without building the view again. Requires the LVGL lock. */
void updateNotice(App* app);
/** Copies the text fields of the view into the state. Requires the LVGL lock. */
void readInputs(App* app);
void createWidgets(lv_obj_t* parent, void* userData);
void destroyWidgets(void* userData);

/** On the app task, without the LVGL lock */
void startApp(App* app);
void handleActions(App* app);
void handleResult(App* app);
void handleCallback(App* app);

}
