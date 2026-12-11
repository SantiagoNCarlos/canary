# Submission checklist

The exact steps for submission day, in order. Target: submit on Sunday 13 December 2026. The hard
deadline is Tuesday 15 December, 14:00 EST (16:00 in Argentina).

The repository is published as a **new** repository with the same name,
`SantiagoNCarlos/canary`, so that no commit outside `main` stays reachable by SHA. Because the
owner and name do not change, every URL in the README, the codelab and Devpost stays valid.

URLs used below:

- Repository: `https://github.com/SantiagoNCarlos/canary`
- Codelab (GitHub Pages, from `docs/` on `main`):
  `https://santiagoncarlos.github.io/canary/supervise-untrusted-process-qnx/`

## 1. The codelab export is up to date

The codelab is published from `docs/supervise-untrusted-process-qnx/`, which `claat` generates
from `codelab/supervise-untrusted-process-qnx.md`. If the codelab changed after its last export,
export it again and commit the result as `DOC-3: export the codelab with claat for GitHub Pages`:

```sh
codelab/build.py --check
claat export -f html -o docs codelab/supervise-untrusted-process-qnx.md
git status --short docs/   # nothing: the committed export is current
```

Then look at it locally with `python3 -m http.server -d docs`, at
<http://localhost:8000/supervise-untrusted-process-qnx/>. Check that:

- the 9 steps are there;
- the durations add up to 55 min;
- the code blocks are intact;
- the "aside" box in step 8 is rendered.

`docs/.nojekyll` is in the repository, so Pages serves the files as they are.

## 2. Final state of `main`

```sh
git status                      # clean
git log --oneline -1 main       # the commit to publish
make target && make test        # no warnings, all tests OK
codelab/build.py --check
make check-target && make deploy && scripts/sup56_batch.sh final 1   # PASS
```

The local `main` was cleaned with `git filter-repo` on 11 December, so it no longer shares
history with the old remote: `git status -sb` shows it ahead and behind `origin/main`, and that is
expected. Never `git pull` or merge `origin/main` before section 4, because that would bring the old
history back. Section 4 publishes the local `main` to a new, empty repository.

## 3. Privacy checks on `main`

Each command must print what its comment says:

```sh
git log -p main | grep -cE '100\.[0-9]+\.[0-9]+\.[0-9]+'      # Tailscale addresses: 0
git log main --format='%ae %ce' | sort -u                      # only the users.noreply.github.com address
git log main --format=%B | grep -ci 'co-authored-by'           # 0
git ls-files | grep -E 'params\.local\.json|\.qlic$|^qnx800/'  # nothing
git ls-files | grep -iE 'session_log|project_brief'           # nothing: these files stay local
git grep -l 'Canary author[s]'                                 # nothing: SPDX headers only
```

## 4. Replace the repository

1. Back up the old remote, branches included:
   ```sh
   git clone --mirror https://github.com/SantiagoNCarlos/canary.git ~/canary-old-remote.git
   ```
2. On GitHub, delete `SantiagoNCarlos/canary` (Settings → General → Delete this repository).
3. Create the new one, public, with no README, license or .gitignore (they come from `main`):
   ```sh
   gh repo create SantiagoNCarlos/canary --public \
     --description "Runtime supervisor on QNX 8.0 for safely updating an untrusted AI controller"
   ```
4. Push **only `main`**: no `--all`, no `--tags`, no `--mirror`. The `backup/pre-filter` tag and
   `exp/aarch64` stay local.
   ```sh
   git push -u origin main
   git ls-remote origin   # only HEAD and refs/heads/main
   ```

## 5. GitHub Pages

1. Settings → Pages → Build and deployment → Source: *Deploy from a branch*; Branch: `main`,
   folder `/docs`. Or:
   ```sh
   gh api -X POST repos/SantiagoNCarlos/canary/pages -f 'source[branch]=main' -f 'source[path]=/docs'
   ```
2. Wait for the deployment (Actions tab, "pages build and deployment"), then check:
   ```sh
   curl -sI https://santiagoncarlos.github.io/canary/supervise-untrusted-process-qnx/ | head -1   # 200
   ```
3. Open the URL in a browser and click through every step.
4. In the About panel, set Website to the codelab URL:
   ```sh
   gh repo edit --homepage https://santiagoncarlos.github.io/canary/supervise-untrusted-process-qnx/
   ```

## 6. License and repository page

```sh
gh repo view SantiagoNCarlos/canary --json licenseInfo,homepageUrl,isPrivate
```

- `licenseInfo` must be Apache License 2.0, and About must show "Apache-2.0 license".
- The README renders, including the GIF and the Mermaid diagram.
- Add topics: `qnx`, `real-time`, `robotics`, `safety`, `microkernel`.

## 7. Link the codelab URL

1. In `README.md` ("Learn more"), add the Pages URL next to the link to the markdown file.
2. Commit with `DOC-3: link the published codelab`, then push.
3. On GitHub, open the README and follow its codelab links: the markdown file and the Pages URL.
4. In `docs/REQUIREMENTS.md`, mark DOC-3 Done with the hash and link of the export commit, then
   commit and push.

## 8. Test from a clean clone of the public repository

In the build VM (where the SDP is), in a new directory, with no file from the working tree (no
`common/params.local.json`, no `build/`):

```sh
git clone https://github.com/SantiagoNCarlos/canary.git ~/canary-final-check && cd ~/canary-final-check
make target && make models && make test   # models first, so the model tests run
make -C codelab/code && codelab/build.py --check
make check-target && make deploy && scripts/sup56_batch.sh clean-clone 1   # PASS
make demo                                                                  # DEMO: PASS
```

If anything fails, fix it on `main`, push, and repeat this section.

## 9. Devpost

First add the video link to the README, under the demo GIF, and to the description (DOC-4).
Commit the README with `SUB-1: link the demo video`, then push.

The form needs:

- the category (Robotics & Medical);
- the description (DOC-4);
- the repository URL;
- the video URL (SUB-1, public on YouTube, under 3:00);
- the codelab URL from section 5;
- the evidence of QNX use: the "Where to find the QNX connection" section of the description,
  which points to the README's "Why QNX" tables.

After submitting, open the public project page and check every link.

## 10. After submitting

- Community Choice post (SUB-3): video plus repository.
- If there is time: a pull request to `qnx/codelabs` with the markdown in
  `markdown/supervise-untrusted-process-qnx/`.
