# Selection preview

From the firmware root, set `RISCV` to the RV32 GCC tool prefix including
the final dash, for example `riscv32-esp-elf-`. Build with the pinned Dessen SDK.

```sh
mkdir -p .artifacts/preview
"${RISCV}gcc" -march=rv32im -mabi=ilp32 -Os -ffreestanding -nostdlib -mno-relax \
  -fno-tree-loop-distribute-patterns -Idessen/sdk -T dessen/sdk/app.ld \
  -Wl,--no-warn-rwx-segments,--defsym=APP_STACK=2048 dessen/sdk/crt0.S dessen/sdk/rt.c \
  test/selection_actions/preview.c -o .artifacts/preview.elf
"${RISCV}objcopy" -O binary .artifacts/preview.elf .artifacts/preview/app.bin
cp test/selection_actions/device.json .artifacts/preview/
```

Copy the preview folder to `/plugins/` on a test card. Enable Plugins on a
build with Dessen. In an EPUB, select a short phrase with accents. Tap
Preview on touch devices. On button-only devices hold Confirm and choose Preview. Expect “Selection received
once”, the plugin folder and the beginning of the JSON. The test checks a
short buffer, a successful retry and a second read.
The display call only previews the first 200 bytes. Tap or press a key
to return. Open the app from Plugins and expect “No selection”.

Copy the folder under a second name and change its label and ID. Choose
each in turn and check the displayed folder and action ID. Cancel from
the list and check that the same range is still selected. Neither app
should open for Clip, Bookmark, Look Up or a dismissed selection.

Try “Translate highlighted text into Spanish” and “Translate highlighted
text into English” as labels. Open the picker in portrait and landscape.
Both language names should be readable. Check that choosing each row
launches the matching action. Repeat with enough actions to scroll and
check that the row height stays the same when the long labels scroll out.

Remove the second copy. Give Preview the same label as the localized
More or Clip button. On touch devices, tapping More must open the
Plugins picker. Dismiss it and check that the passage is still selected.
Restore the original label and put eight unrelated folders in
`/.crosspoint/plugins/` and keep Preview in `/plugins/`. Preview should
still appear. In its manifest, try 17 actions with IDs "1" to "17" and
distinct labels pointing to the same binary. After action 1, insert
one action with a missing binary and one with a duplicate label. Only
the first 16 valid, distinct choices should appear. Swipe up to the
bottom or press Up from the first row. Choose the last action and
check that the preview shows ID "16".
