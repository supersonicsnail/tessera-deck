# Test audit, 26 December 2026

The baseline is 91654a1. The audit covered 88 Python test modules, the native model and rendering tests, the cache benchmark, panel screenshots and both browser suites. The default decision for every case outside the changes below is **keep**. No recent failures alone would be a poor reason to drop a test.

## Good tests

These checks exposed a specific mistake in a PR or reproduced a bug locally. Keep the behaviour covered if the tests move.

| Test | What went wrong | Evidence |
| --- | --- | --- |
| `test_cppcheck_covers_every_firmware_source` | New drawing code was missing from static analysis. A later merge also dropped the split screen sources. | [PR run](https://github.com/supersonicsnail/tessera-deck/actions/runs/48856984439), e6fd8af, 7c1f017 |
| `test_six_t3_rows_match_after_in_place_text_changes`, `test_settled_threads_history_and_restore` | The fast list redraw changed 16,332 pixels and the history transition lost its target. | [PR run](https://github.com/supersonicsnail/tessera-deck/actions/runs/51206005214), d8a8b23 |
| `test_a_mixer_that_changed_just_before_it_opens_leaves_nothing_of_the_screen_before`, `test_an_open_thread_whose_question_came_just_before_it_shows` | A small redraw replaced the queued full screen redraw and left the previous screen visible in the margins. | Local reproduction, b9f84e4 |
| `test_a_restored_backup_is_edited_in_the_panels_grid` | A restored layout put keys in the wrong cells. | Local regression check, 3f61df1 |
| `test_a_save_the_server_merged_keeps_the_tray_value_for_the_next_save`, `test_an_undo_after_a_merge_keeps_what_another_program_saved` | Saving or undoing in the editor could revert changes made from the tray. | Local regression checks, 3f61df1 |
| Windows discovery of `test_t3_bridge` | Importing a POSIX-only dependency broke Windows discovery. | [PR run](https://github.com/supersonicsnail/tessera-deck/actions/runs/48598318382), 4e38a4b |
| Separate simulator build and panel jobs | The simulator depended on the build machine's path to the partition table. A single startup fault caused many apparent test failures. | [PR run](https://github.com/supersonicsnail/tessera-deck/actions/runs/51857098168), 6d56472 |

## Decisions

**Delete** the standalone requirements hash self-comparison, the test of the test helper for echoed text, the bug form wording check, and the regular expression that tried to reproduce the native linker. Native builds still link the UI. The notification tests still check actual replies for leaked input.

**Consolidate** the default profile load into the grid checks, lock membership into the stronger version check in `test_supply_chain`, both window close paths into subtests, and the non-ASCII HTTP token and executable suffix cases into their existing input tables. Both valid and invalid inputs remain.

**Trim** obsolete assertions about the old Apps page and panel menu, the redundant base class and slot checks, the empty cleanup, the always-true wait, an unused mock wrapper, an image upload forwarding lambda and an unconditional browser success message. Check the controller's returned layout size directly. Keep import and migration tests for older files that users can still open.

## Failure history

The 30-day window ending 26 December included 346 PR workflow runs. Excluding 49 cancellations and counting both attempts of two reruns gives 299 completed attempts. There were 30 failed attempts across 115 failed jobs. Grouping by run avoids counting the same error once for every Python version.

Two initial failures passed on a retry of the same revision. This gives a conservative **2/299 (0.67%)** intermittent failure rate across workflows, or **2/126 (1.59%)** for the CI workflow alone. [A desktop session was not ready](https://github.com/supersonicsnail/tessera-deck/actions/runs/48180407382) and [a Windows connection was aborted](https://github.com/supersonicsnail/tessera-deck/actions/runs/48184646413). Other failures sometimes included similar errors alongside genuine defects. An unchanged retry is evidence of intermittency, not proof of the underlying cause.

| Primary reason for a failed attempt | Attempts |
| --- | ---: |
| Passed on an unchanged rerun | 2 |
| Firmware source coverage, static analysis or native linking | 10 |
| Dependency vulnerability reported by audit | 5 |
| Bridge build environment or container import | 5 |
| Windows bridge discovery, T3 rendering/history, platform boundaries or stale expectations | 5 |
| Browser setup, editor fixture or simulator relocation | 3 |

The local review searched 27,620 activity entries in 284 other project threads. Repeated output, truncated logs, missing dependencies, broken fixtures and failures on an unchanged baseline were not counted as product bugs. Local history is evidence for individual checks, not a denominator for a failure rate.
