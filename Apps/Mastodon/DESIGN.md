# Mastodon design notes

Notes for changing the app. The user-facing behaviour is in `README.md`.

## Request flow

- Widgets only push actions (`pushAction()`). The app task applies them in `apply()` (`main/Source/Controller.cpp`) and queues a `Job`.
- The `Worker` runs `execute()` (`main/Source/Api.cpp`) off the LVGL thread. `handleResult()` applies the `ApiResult` under the LVGL lock and re-renders.
- A result carries the id it was asked for (`accountId`, `query`, `poll.id`). It is applied only while that id is still the one shown. Otherwise it is dropped, for example a profile result that arrives after the user left the profile.

## Posts exist in several copies

A post is held in the timeline, the pinned and profile lists, the search results, `App::opened` (the detail view) and each `NavEntry::opened` in the history.

- Every change to a post (favourite, boost, poll vote, pin) goes through `changeWhere()`, which updates all copies, including the history. Otherwise Back shows a stale post.
- A poll vote result resets the selection only when that poll is still the open one. The selection belongs to a poll id.

## Navigation

- `navigate()` saves the current view with its post and profile id before it switches. `returnView()` restores them and reloads the profile when it is a different one.
- Set `app->view` directly only for root transitions (sign-in, timeline reset, compose). Views reached from another view go through `navigate()`.
- Compose returns through `composeReturn`, not the history.
- `forgetAccountViews()` runs on sign-in, sign-out and a server change.

## Limits

Each limit is enforced in the parser and stated in the README, so change both together.

- Timeline: 60 posts (`MAX_TIMELINE`). Profile posts: the same limit.
- Search: 10 accounts and 10 posts.
- Poll: 8 options. A vote can only name those options.

## API

- `OAUTH_SCOPE` lists the scopes. A token signed in before a scope was added answers 403. Add the operation to `needsNewScope()`, so that the error asks the user to sign in again.
- `field(key, value)` encodes the value only, not the key. A key such as `id[]` is sent as it is. The tests expect this.
- Ids in paths are checked with `validStatusId()` before a request is built.
- Parsers are transactional: on failure the outputs are left unchanged. The host tests check this.

## Tests

`tests/run.sh` covers the parsers and the request building with a mock HTTP client. The views and the LVGL code are only checked by building for the simulator and by running it.
