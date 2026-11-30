# Working on Linux Perpetua

Perpetua maintains a shared arm64 kernel tree and a separate build for each
device with an Android bootloader. Base changes on the target
`perpetua/v<version>` release branch. Use the device's reference kernel as
hardware evidence and import only the support missing from Perpetua. Verify the
initial port before making one evidence-backed fix at a time.

## Read before changing a device

- [Perpetua README](.github/README.md) and [device layout](devices/README)
- [Device import procedure](.claude/skills/add-device/SKILL.md) and
  [private record template](.claude/skills/add-device/record.md)
- [Perpetua contribution rules](.github/CONTRIBUTING.md) and the kernel's
  [coding style](Documentation/process/coding-style.rst),
  [patch guide](Documentation/process/submitting-patches.rst) and
  [AI contribution rules](Documentation/process/coding-assistants.rst)
- [Kernel build requirements](Documentation/process/changes.rst) and
  [LLVM build guide](Documentation/kbuild/llvm.rst)
- For devicetree changes, read the [DTS style guide](Documentation/devicetree/bindings/dts-coding-style.rst),
  [binding guide](Documentation/devicetree/bindings/writing-schema.rst) and
  [handoff binding](Documentation/devicetree/bindings/arm/fdt-handoff.yaml).

## Changes and review

- Document each new board compatible in its binding. Describe board wiring in
  the DTS and reuse the tree's SoC dtsi. Keep shared SoC changes separate.
  Keep Kconfig fragments minimal and at the narrowest applicable layer. Use
  standard drivers and follow the import procedure's driver restrictions. Set
  `CONFIG_BUILTIN_DTB_NAME` in the device fragment.
- Use small, reviewable topic commits in the order described by
  `CONTRIBUTING.md`. Prefer mainline or linux-next backports with
  `git cherry-pick -x`, then patches posted for review, then a narrowly
  adapted reference implementation. Record provenance, preserve authorship
  and license notices, and follow the kernel's
  [SPDX rules](Documentation/process/license-rules.rst).
- Follow the destination's trailer rules. Perpetua PRs do not require
  `Signed-off-by`. For Linux submissions the human contributor certifies the
  DCO and adds their own sign-off. Agents must never add a sign-off. Follow
  the kernel's `Assisted-by` guidance for assisted patches.
- Commit with the host's Git and the identity in its configuration, never as
  an agent or a sandbox user. Do not override the author or committer
  (`--author`, `-c user.*`, `GIT_AUTHOR_*`, `GIT_COMMITTER_*`); if the host has
  no `user.name` or `user.email`, ask the contributor. Credit agents only
  with `Assisted-by`.

## Host verification

Run from the repository root. Set `DEVICE` to the device codename, `OBJDIR`
to a dedicated out-of-tree build directory, and `BASE` to the commit before
the first device patch. Use the same toolchain for configuration and build.

```sh
env ARCH=arm64 LLVM=1 devices/config "$DEVICE" "$OBJDIR"
env ARCH=arm64 LLVM=1 make O="$OBJDIR" -j4 Image modules dtbs
devices/check "$DEVICE" "$OBJDIR" "$BASE"
```

Run these in order and resolve configuration failures before the full build.
Check each patch with `scripts/checkpatch.pl` (`--no-signoff` for Perpetua
patches without sign-offs). Run `dt_binding_check` for changed schemas and
`dtbs_check` for affected boards with the same build settings. Rebuild and
recheck devices that use changed shared code.

Run `devices/handoff/test BUILTIN.dtb STOCK.dtb KERNEL-START KERNEL-END`
with stock fixtures and measured physical bounds as described in the import
procedure. Expect exit 0 for the matching pair and exit 2 for cross-device
pairs in both directions. Record unavailable fixtures and incomplete checks.

## Device access and local state

- Keep validation on the host until the applicable build and handoff checks
  pass. Require explicit authorization for device writes and verify backups
  and the recovery path first. Follow the import procedure's partition limits
  for any authorized `fastboot flash`. Never change the active slot, use EDL
  writes or erase partitions as part of bring-up.
- Record the revision, config, toolchain, commands, results and artifact
  hashes in the device workspace. Record boot progress and the feature matrix
  once hardware tests are authorized. Review logs and stock DT fixtures for
  serial numbers, board addresses and other private data before sharing.
- Keep firmware, backups, private records, raw logs and build outputs outside
  the source tree. Use Git's local excludes for personal repo files and
  global excludes for editor artifacts. Reserve the tracked `.gitignore` for
  shared build artifacts. Review staged changes and keep personal agent
  settings out of contribution commits. Preserve existing worktree changes and
  leave tracked changes visible to Git.
