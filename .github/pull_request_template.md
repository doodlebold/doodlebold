<!-- Title: one tag, then a plain sentence, ending in [skip ci]. For example: [Fix] Keep the colour wheel whole when tabbed [skip ci] -->

## Summary
<!-- One or two sentences, then each change as a short line under its tag. Leave out a heading with nothing under it. -->

**Features**
-

**Fixes**
-

**Changes**
-

## Related Issue(s)
- Closes #

## Type of Change
- [ ] Bug fix (something was wrong)
- [ ] New feature (something new)
- [ ] Change (to what is already there: behaviour, look, wording or speed)
- [ ] Breaking change (files, settings or keys from earlier builds behave differently)
- [ ] Maintenance (tests, build, tools or docs; nothing users see)

## How Has This Been Tested?
- [ ] Unit tests (`doodlebold_unit_tests`, offscreen)
- [ ] UI tests (`doodlebold_ui_tests`, offscreen, at 100 % and 150 % UI size)
- [ ] Brush pixels identical (`ctest -L brush-pixels-all`), or the change agreed with a picture
- [ ] Thread or address sanitizer (`linux-thread-sanitizer`, `linux-address-sanitizer`), for threads, memory, file reading or plugins
- [ ] Windows (`windows-msvc`)
- [ ] By hand in a build

**Test environment / steps to reproduce:**
<!-- System, compiler and Qt version, and the preset. For a fix, the steps that showed the fault. -->
1.
2.

## Screenshots / Screen Recordings
<!-- Required for a change to the interface: before and after. -->

## Checklist
- [ ] The title and every commit start with `[Feature]`, `[Fix]` or `[Change]` and end in `[skip ci]`.
- [ ] No magic numbers: each value that tunes behaviour is a named constant with a comment saying what it is and why.
- [ ] Interface values come from the Theme tokens, and `tools/lint_ui_theme_tokens.py` passes.
- [ ] Test names are at most 35 characters (`tools/lint_test_names.py`).
- [ ] I have added tests that prove the fix works or the feature does what it says.
- [ ] Files saved by earlier builds still open, and `docs/brush-engine/` is updated for any brush-engine value.
- [ ] No code, tables or data copied from another painting program.
- [ ] My changes add no new warnings or errors.

## Additional Notes / Risk & Rollback
<!-- What could go wrong, what wasn't tested, and how to undo it. -->
