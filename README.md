# GlassineOS/packages

Alpine package recipes of GlassineOS (aports layout, `APKBUILD` + `abuild`), and the
CI that builds, signs and publishes them to

    https://pkgs.glassine.org/alpine/v3.24/glassine

It is published for three architectures, each a directory below that URL:

- `aarch64`: every recipe whose `arch=` allows it (the Note Air and everything on it);
- `armv7`: only the recipes listed in `arches/armv7`: what the Reader, the small system for
  32-bit e-readers, installs from here (GlassineOS/images `specs/006-reader-image`). Its
  `sway-glassine` is built without Xwayland;
- `x86_64`: only the recipes listed in `arches/x86_64`, which are what the PC stages of
  GlassineOS/images (`glassine-common`, `desktop`, `device-uefi-pc`) install from here
  (`glassine-keys`, `glassine-deploy`, `glassine-reboot`, the desktop: `sway-glassine`,
  `glassine-shell`, `glassine-home`, `glassine-ui`, `wvkbd-glassine`, handwriting and its
  models, the planner, the assistant). PCs take everything else, Mesa included, from Alpine.

`glassine-epdd-controller` is the same daemon built for a panel with a display controller of
its own, `arch="armv7"`; it takes `glassine-epdd`'s place on such a device.

Recipes for the Note Air's hardware (`forks/mesa`, `glassine-epdd`, `glassine-slot`,
`qrtr-diag-sink`, `device-onyx-noteair`,
`mesa-flatpak-glassine`) are `arch="aarch64"`. A recipe published for PCs is added to
`arches/x86_64`.

## Using the repository

GlassineOS images already have the repository line and the signing key, and the
`glassine-keys` package keeps both up to date. On another Alpine v3.24 system on aarch64
or x86_64,
put the public signing key, served under `keys/` on the same site
(`https://pkgs.glassine.org/keys/`, the same file as `keys/glassine-keys/*.rsa.pub` here),
into `/etc/apk/keys/` and add this line to `/etc/apk/repositories`:

    https://pkgs.glassine.org/alpine/v3.24/glassine

The line has no architecture: apk adds it (`/aarch64`, `/armv7`, `/x86_64`) itself. The site's landing page,
written by `scripts/site.sh`, says the same.

## Layout

| Directory | Holds |
|---|---|
| `keys/` | `glassine-keys`: the repository's public signing keys, the retired ones + the repository line; `signing`: which keys sign |
| `device/` | device packages (`device-onyx-noteair`, …; kernels are built by the `images` stages, not packaged) |
| `glassine/` | our own software |
| `forks/` | patched upstream software, renamed and installed beside the original (`sway-glassine` installs `/usr/bin/sway-glassine`, Alpine's `sway` stays), or an Alpine recipe rebuilt with our patches under Alpine's names (`mesa`, `koreader`) or from our fork (`drawy`, which v3.24 doesn't have); also one package of our own, `mesa-flatpak-glassine`, which ships the Flatpak GL extension bundles (see Flatpak GL extension below) |
| `flatpak/` | Flatpak builds that devices get through a package here (see below) |
| `arches/` | `armv7`, `x86_64`: the recipes published for each (see above) |
| `scripts/` | build and docker-build, docker-sign with its two halves merge and sign (see Signing), rotate-key (see Changing the key), pin, changed, retain (which published versions stay) and site (landing page) scripts, see Building and CI |
| `.github/` | the workflows (`build`, `publish`, `checksum`, `flatpak-gl`, `rotate-key`, `safety`) and `dependabot.yml` |

A recipe directory has the name of its main package. Sources come from tags or pinned
commits of the GlassineOS repositories (checksum in the recipe); patches live in those
repositories, not here, apart from packaging fixes. The exception is a recipe that rebuilds
Alpine's own package with a few patches (`forks/mesa`): it keeps Alpine's recipe and source
tarball, and the patches sit next to it, as in aports.

## Branches

`main` builds for Alpine v3.24 (the release GlassineOS images use). The release lives
in one place per script (`BRANCH` in `scripts/build.sh`, `REPO_URL` in
`.github/workflows/publish.yml`, `_branch` and a new `pkgrel` in `keys/glassine-keys`,
the container in `scripts/docker-build.sh`, `BRANCH` and the containers in
`scripts/docker-sign.sh`). When we move to the next Alpine release,
the old one keeps its recipes on a `<release>-stable` branch, as in aports
(`3.22-stable` so far).

Only `main`'s release is published: Pages replaces the whole site on each deploy, so
an older release's repository stops being served at the first publish of the new one.
After a release change, run `publish` by hand with `all`, because the new repository
starts empty and a normal run builds only what changed. `glassine-keys` moves an
installed system to the new repository line on upgrade.

## Building

    scripts/docker-build.sh device/device-onyx-noteair

builds in a clean `alpine:3.24` container into `out/alpine/v3.24/glassine/<arch>/`,
signed with a throwaway key, always: a build refuses to start with `ABUILD_PRIVKEY` set
(see Signing). The packages are of the host's architecture: aarch64 on an arm64 host, x86_64 on an x86-64
host. `ARCH=armv7` builds for 32-bit ARM on an arm64 host whose processor runs 32-bit
programs (GitHub's arm64 runners, where CI builds it). For aarch64 on another host use an arm64 machine (the kernel takes hours under
QEMU). Pin a source with `scripts/pin-source.sh URL [NAME]` (fails on HTTP
errors and broken archives; the `checksum` workflow runs it on a GitHub runner when
GitHub rate-limits your network). `scripts/changed.sh [--arch ARCH] BASE` lists what changed since `BASE`, in build
order (keys, glassine, forks, device, and a recipe after the listed ones it depends on); with `--arch`, only the recipes published for
`ARCH`, and a change to a recipe's `arch=` line alone builds nothing for an
architecture it already built for (so limiting a recipe to aarch64 doesn't rebuild
the published aarch64 packages). `scripts/test-changed.sh` checks it.
`scripts/unpublished.sh --arch ARCH INDEX` lists the recipes published for `ARCH` whose
current version (`pkgname` at `pkgver-rpkgrel`) the published `APKINDEX` lacks;
`scripts/test-unpublished.sh` checks it, and that every recipe's `pkgname`, `pkgver`
and `pkgrel` are plain values.

A recipe may depend on packages of other recipes here: the build resolves those from
the published repository when they aren't rebuilt in the same run (so on an
architecture without a published repository, build them together).

## CI

- `build`: pull requests and branches. Builds the changed packages with a throwaway
  key, per architecture on a native GitHub-hosted runner (arm64, x86-64), and keeps them
  as an artifact for 14 days. An architecture with nothing published yet builds all
  its recipes.
- `publish`: `main`. Per architecture, on a native runner, the build job builds the changed
  packages (those the push changed, and every recipe whose version the live index
  lacks, so a push whose own run was replaced in the queue, failed or was cancelled is
  built by the next run; a version bump is what gets a change published for sure;
  the select job waits until GitHub Pages' CDN serves indexes at least as new as the
  last deployment, so a run queued behind another doesn't build that one's packages
  again), with a throwaway key. Then, per architecture, the sign job signs them with the
  repository key (a secret of the `release` environment, one approval per architecture;
  all wait at the same time), takes every other package from that architecture's live
  repository (its recipe must still be published for it), indexes and signs the index (see
  Signing). The approval comes after the builds, so look at their logs before giving it, and
  give it within 7 days: the built packages are kept that long. An architecture with nothing to build carries its live
  repository forward; one with nothing published yet builds all its recipes. Then one
  job puts all architectures and a landing page that `scripts/site.sh` writes (key and
  repository line, see Using the repository) into one site and deploys it to GitHub
  Pages, which replaces the whole site each time. Earlier versions stay for a while,
  see Earlier versions.
  By hand (`workflow_dispatch`): a list of package directories, `all`, or `missing`
  (only the recipes whose version is not published); `select_only` prints the
  selection and builds nothing, beside a running publish.
  Needs the repository to be public (environments and Pages on private repositories
  need a paid plan).

## Earlier versions

GlassineOS/images installs the exact versions its locks name (`stages/*/lock` for
aarch64, `stages/*/lock.<arch>` for the others), and
only a lock refresh moves them, so a publish must not take a locked version away. The
repository therefore keeps earlier versions beside the newest in the same signed
`APKINDEX` (apk takes several versions of one name: `apk add name` installs the newest,
`apk add name=version` that one). `scripts/retain.sh` decides, at each publish, per
package name:

- the newest version stays (as before, only while its recipe exists);
- an earlier version stays for 30 days after a newer one replaced it;
- a version that a lock of GlassineOS/images `main` for that architecture names stays,
  whatever its age (the sign job reads the locks from a fresh clone; if the clone
  fails, only the 30 days hold, with a warning);
- if an architecture's packages together exceed its share of the 900 MiB cap (aarch64
  612 MiB, armv7 160 MiB, x86_64 128 MiB, `CAP` in `publish.yml`), its replaced versions that no lock
  names go, longest-replaced first; if the newest and the locked versions alone exceed
  it, the publish fails. The site job checks that the whole site stays under 900 MiB.

A version rebuilt under the same version string replaces the published file, as before.
Raise `pkgrel` with every change to a recipe, also one that only adds an architecture: the publish
rebuilds the package for all of them, and a cached copy of the old file then fails its checksum.
`scripts/test-retain.sh` checks the rule on made-up indexes (the `build` workflow runs it).

Sizes, measured 2026-11-15: the site holds 49 packages, 97 MiB. The largest are
`mesa-flatpak-glassine` (47 MiB per version) and
`mesa` (12 MiB); everything else is under 6 MiB a recipe. In the 30 days before,
`glassine-shell` (3 MiB) had 19 versions, `mesa-flatpak-glassine` 3, `sway-glassine` and
`wvkbd-glassine` 7, `glassine-deploy` and `device-onyx-noteair` 13 (both tiny), and
`publish` succeeded up to 16 times a day. The x86_64 directory is about 0.1 MiB
(`glassine-keys`, `glassine-deploy` with its `-doc`, `glassine-reboot`; measured in a
local build 2026-11-16), so x86_64 takes almost nothing of the cap. At that rate the replaced versions add about
165 MiB (two `mesa-flatpak-glassine` and eighteen `glassine-shell` versions are most of
it), so the site settles near 260 MiB. GitHub Pages limits a site to 1 GB (hence the
cap) and has a soft bandwidth limit of 100 GB a month: a publish that downloaded the
whole site each time would use about 4 GB a day, so the sign job keeps the last
publish's packages in an Actions cache (`work/published`, with its `APKINDEX.tar.gz`)
and downloads only when that index is not the one Pages serves (a failed deploy, an
evicted cache). A Pages deployment times out after 10 minutes; the deploy step waits up
to 20 for the file sync, which grows with the site.

## Flatpak GL extension

Flatpak apps don't use the system Mesa: they take Mesa from a GL extension of their
runtime, Flathub's `org.freedesktop.Platform.GL.default` unless told otherwise. Ours is
`org.freedesktop.Platform.GL.glassine`, built by
`flatpak/org.freedesktop.Platform.GL.glassine/build.sh BRANCH` from the same Mesa
version and `glassine-*.patch` files as `forks/mesa`: freedreno, llvmpipe as the GL
fallback and lavapipe for Vulkan, with the libLLVM they need from the Sdk's LLVM
extension (`org.freedesktop.Sdk.Extension.llvm22`, the LLVM `forks/mesa` uses). A
session selects it with `FLATPAK_GL_DRIVERS=glassine:default`. It is built for each
runtime branch apps use (`25.08`, `26.08`), since an extension only applies to a
runtime with the same GL version. For those branches it replaces GL.default: the
`mesa-flatpak-glassine` package masks and removes GL.default's `BRANCH` and
`BRANCH-extra` refs, and an app on any other runtime branch still gets GL.default.

- Its `libgallium` is `libgallium-<version>-glassine.so`, so it never collides with
  GL.default's when both carry the same Mesa version.
- Its `[ExtensionOf]` priority is 10: Flatpak orders GL extensions by priority, then by
  name, never by `FLATPAK_GL_DRIVERS`, and the first one supplies the merged EGL vendor
  file, Vulkan ICD files and DRI drivers. The EGL vendor file and lavapipe's ICD file
  name our libraries by their full paths.
- `check.sh BRANCH` installs the bundle into an empty system installation, pins and
  masks it, runs `uninstall --unused` and `update`; then, with GL.default masked,
  installs the runtime and checks that GL.default stays out and that in a sandbox EGL
  gives a GLES2 context from our Mesa and Vulkan lists lavapipe, with our libgallium,
  libLLVM and libvulkan_lvp loaded (`probe.py`); then, with GL.default beside it, that
  the merged EGL vendor file, ICD file and DRI driver are ours and the same libraries
  load.

The `flatpak-gl` workflow builds and checks both branches on an arm64 runner for pull
requests and branches (artifact, 14 days). On `main` it creates the release
`gl-glassine-<Mesa version>-r<forks/mesa pkgrel>-<release>` with the bundles and their
commits, once per tag, after an approval in the `flatpak-release` environment (its own,
so the job that writes releases never sees the signing key; same reviewers, `main`
only, no secrets). A patch change in `forks/mesa` raises its `pkgrel` and so makes a
new release; a change to the extension's own build raises the number in
`flatpak/org.freedesktop.Platform.GL.glassine/release`. Devices don't download
it: a package here ships the bundles and installs them at boot, so it works offline.

## Signing

A build runs code we didn't write: the upstream's build scripts and those of everything it
downloads. That code runs as the user abuild signs as, has the network, and can become root
in its container. So it could read any key the build has, and with the repository's key
sign packages that every device installs. Building and signing are therefore apart:

| | Build job | Sign job |
|---|---|---|
| Runs | `scripts/docker-build.sh` | `scripts/docker-sign.sh` |
| Code from recipes and packages | yes | never: packages are only read |
| Repository keys | never; a throwaway key per run | yes (`release` environment, after an approval) |
| Hands on | an artifact, treated as untrusted | the repository |

The sign job has a runner and a checkout of its own, and uses two containers:
`scripts/merge.sh` downloads the live repository and never has the key, `scripts/sign.sh`
has the key and no network. `sign.sh` replaces a package's throwaway signature only if the
package

- belongs to a recipe this run was to build, at the version the recipe has on `main`;
- is for this architecture and named after its own name and version;
- has contents that match the hash in its signed part;

and only if each recipe built gave its main package. A package from the live repository or
the cache must already carry the signature of a key in `keys/glassine-keys`; it is signed
again when `keys/signing` has changed since. Anything else fails the publish,
and nothing is deployed. `scripts/test-sign.sh` checks all of this with made-up keys, and
that no other job in the workflows has the key (the `build` workflow runs it).

What this doesn't cover: a malicious source or build dependency can still put something bad
into the package being built, and that gets signed. Pinned sources and the approval are what
stands against it. What it can't do is take the key and sign more on its own, so the repository
is clean again with that package's next good version, without a new key for every device.

## Signing key

RSA keys, named by the day they were made. `keys/signing` says which key signs and which
secret of the `release` environment holds it (`ABUILD_PRIVKEY` or `ABUILD_PRIVKEY_2`, they
take turns). The private half exists there and in an encrypted, offline backup with the
maintainer. `scripts/rotate-key status` says where things are.

### Changing the key

There is no schedule: change it when it may have leaked, was lost, or as a rehearsal once a
year. For a while everything carries two signatures, and apk takes a package or an index
when it trusts either, so there is no moment at which a device has the wrong key.

1. The maintainer runs `scripts/rotate-key start --backup FILE`. It makes the key, writes
   the encrypted backup, stores the secret, and opens a pull request here and one in
   GlassineOS/images. Merge both. (`--dry-run` shows the changes and stores nothing.)
2. Approve the publish. It signs everything with both keys, the packages published before too.
3. The images' lock refresh takes the new `glassine-keys`, and the next base brings the key
   to the devices. That way doesn't lean on the old key: a system update is signed with the
   channel key (GlassineOS/images `docs/artifacts.md`, "The channel key"). Devices look for
   one every 6 hours and run it after their next restart. They don't report back, so nobody
   can see which have it; one that was off for long gets it the same way later.
4. Once the images' locks have had the key for 30 days, the `rotate-key` workflow (weekly)
   opens the pull request that retires the old one. After that merge and its publish, only
   the new key signs, and `glassine-keys` deletes the old one from devices. It is listed in
   `keys/glassine-keys/retired-keys`, so a system update doesn't carry it over from the
   system before either (`glassine-deploy` from GlassineOS/boot with spec 003 FR-007).

**Stolen:** the same, without waiting: after the publish of step 2, `scripts/rotate-key
retire --stolen`, and a new base as soon as it can be built. Say so publicly. Until a device
runs that base it trusts the old key; to use that, a thief must also get between the
device and `pkgs.glassine.org`.

**Lost:** the secret in GitHub still signs, so change it as usual. If the secret is gone too,
there can't be two signatures: after `start`, delete the lost key's line from `keys/signing`
in its pull request, but leave its public half in `glassine-keys`. The next publish then signs
everything again with the new key alone, and devices can't install packages until they
run a base that has it.

`scripts/test-rotate-key.sh` runs a whole change on made-up repositories.

The secrets stay in the `release` environment. Don't make one a repository or organization
secret: every job could read it then, builds included.

## License

GPL-2.0-or-later (`LICENSE`) for the recipes and scripts. The packaged software keeps
its own license (`license=` in each recipe).
