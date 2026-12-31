# CLAUDE.md — GlassineOS/packages

Alpine package recipes (see `README.md`). Every change: build the changed packages
locally (`scripts/docker-build.sh DIR…`) or in the `build` workflow before merging.

- Nothing vendor-owned in a recipe, a package or this repository: no firmware, blobs,
  dumps, private keys. Firmware packages extract from the device, they never ship it.
- Recipes follow Alpine aports conventions; the directory is named after the main
  package; sources are pinned (commit or tag + sha512sums).
- **The signing key and code from a recipe never meet** (`README.md`, Signing). Only the
  `sign` job of `publish.yml` has `ABUILD_PRIVKEY` and `ABUILD_PRIVKEY_2`, and only `scripts/sign.sh` uses it.
  - Never pass it, or the `release` environment, to a build, a test or another job, also not
    to get a failing publish through.
  - In the `sign` job and in `docker-sign.sh`, `merge.sh` and `sign.sh`, never run, source or
    install anything a build made or a recipe defines. Read values from an `APKBUILD` with
    `sed`, as `val` does. What a build hands over is untrusted input.
  - `sign.sh` runs without network. What it needs from outside, `merge.sh` downloads.
  - Actions in the `sign` job are pinned to commits.
  - A check in `sign.sh` that refuses a package is a finding: say what it refused, don't
    loosen it. After changing any of these, run `scripts/test-sign.sh` (needs Docker); a new
    check gets a case there that fails without it.
  - Never ask for the real key. Test with one you make (`openssl genrsa`) and its public half
    in `keys/glassine-keys/` of a throwaway copy, never of this checkout.
- Approving a publish is the person's to do, never an agent's. So is `scripts/rotate-key start`
  (it makes a real key): an agent runs it with `--dry-run` only. `retire` opens a pull
  request; run it when the person asks, and leave `--stolen` and the merge to them.
- `keys/signing`, `retired-keys` and the `glassine-keys` recipe change through `rotate-key`, not
  by hand. Never take a key off `retired-keys`: devices would keep it again.
- Never commit a private key. Only `keys/glassine-keys/*.rsa.pub` belongs here.
- Commits carry an `Assisted-by:` or `Co-Authored-By:` trailer. Never add
  `Signed-off-by`. Run `.glassine/org/scripts/safety-scan.sh --staged` before committing.
- Organization guidance for coding agents, including the project knowledge search
  (run `git submodule update --init` if the import below is missing):

@.glassine/org/AGENTS.md
