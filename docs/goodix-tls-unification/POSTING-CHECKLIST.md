# Posting checklist — org RFC issue

**⚠️ DO NOT POST until Sugeeth reviews `ORG-ISSUE-DRAFT.md`.** This file is the
procedure only; nothing here has been run. No secrets are stored in this repo:
authentication uses the `gh` CLI's own token store (`gh auth login` /
`GH_TOKEN` from the environment), never a literal token in a file, script, or
commit.

## Pre-post checks

- [ ] `ORG-ISSUE-DRAFT.md` reviewed and approved (status table matches
      `git log --oneline -12` on `goodix-tls-unification`).
- [ ] PR #51's head is still `f37bae9` (untouched; do not push to
      `goodix55a2-standalone`).
- [ ] `goodix-tls-unification` branch pushed and current (`git status` clean,
      `git log -1` shows `a6a8fe1` or later).
- [ ] 24/24 unit tests green and `meson test --suite drivers goodix55a2` green
      on both 1.94.5 and 1.94.100 (re-verify on the posting machine if the
      last green run was on another host).
- [ ] `gh auth status` succeeds for `goodix-fp-linux-dev/libfprint`.

## Post

Use `gh` with the draft body, so the posted issue matches the reviewed text
exactly. Extract the body between the `## Body` marker and EOF, then post:

```sh
cd /tmp/opencode/lane-rfc   # or wherever the worktree lives
awk '/^## Body$/{flag=1; next} flag' docs/goodix-tls-unification/ORG-ISSUE-DRAFT.md \
  > /tmp/org-issue-body.md
gh issue create \
  --repo goodix-fp-linux-dev/libfprint \
  --title 'RFC: test-first consolidation of Goodix non-MoC (host-TLS/PSK) drivers into a shared core + device profiles' \
  --body-file /tmp/org-issue-body.md
rm /tmp/org-issue-body.md
```

Token handling: `gh` reads its token from the local keyring / `GH_TOKEN`
environment variable. Do not paste a token into the command line, the body
file, or this document. If `GH_TOKEN` is used, export it from the secret
manager in the shell that runs the command and unset it afterwards.

## Rollback

- **Close the issue** (keeps the audit trail, preferred for a wrong body):
  ```sh
  gh issue close <number> --repo goodix-fp-linux-dev/libfprint
  ```
- **Edit the body** instead of closing, for a small correction:
  ```sh
  gh issue edit <number> --repo goodix-fp-linux-dev/libfprint --body-file /tmp/org-issue-body.md
  ```
- **Delete** only if the issue was posted in error before any maintainer
  replied:
  ```sh
  gh issue delete <number> --repo goodix-fp-linux-dev/libfprint --yes
  ```
