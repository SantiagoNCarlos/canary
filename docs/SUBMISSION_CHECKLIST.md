# Submission checklist

The exact steps for submission day, in order. Target: submit on Sunday 14 December 2026. The hard
deadline is Monday 15 December, 14:00 ET.

The repository is published as a **new** repository with the same name,
`SantiagoNCarlos/canary`, so that no commit outside `main` stays reachable by SHA. Because the
owner and name do not change, every URL in the README, the codelab and Devpost stays valid.

URLs used below:

- Repository: `https://github.com/SantiagoNCarlos/canary`
- Codelab (GitHub Pages, from `docs/` on `main`):
  `https://santiagoncarlos.github.io/canary/supervise-untrusted-process-qnx/`

## 1. The day before: export the codelab

`claat` is the tool the QNX Codelabs site uses to turn the markdown into a web page.

1. Install it (a single Go binary):
   ```sh
   curl -sSL -o ~/.local/bin/claat https://github.com/googlecodelabs/tools/releases/latest/download/claat-linux-amd64
   chmod +x ~/.local/bin/claat
   ```
2. Export:
   ```sh
   codelab/build.py --check
   claat export -f html -o docs codelab/supervise-untrusted-process-qnx.md
   ```
   This writes `docs/supervise-untrusted-process-qnx/index.html`, plus `img/` if needed.
3. Open `docs/supervise-untrusted-process-qnx/index.html` in a browser. Check that:
   - the 9 steps are there;
   - the durations add up to 55 min;
   - the code blocks are intact;
   - the "aside" box in step 8 is rendered.
4. Commit it: `DOC-3: export the codelab for GitHub Pages`. `docs/.nojekyll` is already in the
   repo, so Pages serves the files as they are.

## 2. Final state of `main`

```sh
git status                      # clean
git fetch && git status -sb     # main...origin/main, nothing ahead or behind
make target && make test        # no warnings, all tests OK
codelab/build.py --check
make check-target && make deploy && scripts/sup56_batch.sh final 1   # PASS
```

## 3. Privacy checks on `main`

Every command must print nothing (or 0):

```sh
git log -p main | grep -cE '100\.[0-9]+\.[0-9]+\.[0-9]+'      # Tailscale addresses: 0
git log main --format='%ae %ce' | sort -u                      # only the users.noreply.github.com address
git log main --format=%B | grep -ci 'co-authored-by'           # 0
git ls-files | grep -E 'params\.local\.json|\.qlic$|^qnx800/'  # nothing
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
4. In `docs/PROJECT_BRIEF.md`, tick DOC-3 with the hash of the export commit.

## 8. Test from a clean clone of the public repository

In the build VM (where the SDP is), in a new directory, with no file from the working tree (no
`common/params.local.json`, no `build/`):

```sh
git clone https://github.com/SantiagoNCarlos/canary.git ~/canary-final-check && cd ~/canary-final-check
make target && make test && make models
make -C codelab/code && codelab/build.py --check
make check-target && make deploy && scripts/sup56_batch.sh clean-clone 1   # PASS
make demo                                                                  # DEMO: PASS
```

If anything fails, fix it on `main`, push, and repeat this section.

## 9. Devpost

The form needs:

- the category (Robotics & Medical);
- the description (DOC-4);
- the repository URL;
- the video URL (SUB-1, public on YouTube, under 3:00);
- the codelab URL from section 5;
- the evidence of QNX use: the README's "QNX features used" table.

After submitting, open the public project page and check every link. Then tick SUB-2 in the brief.

## 10. After submitting

- Community Choice post (SUB-3): video plus repository.
- If there is time: a pull request to `qnx/codelabs` with the markdown in
  `markdown/supervise-untrusted-process-qnx/`.
