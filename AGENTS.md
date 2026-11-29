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
