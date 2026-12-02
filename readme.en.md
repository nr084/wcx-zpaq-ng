# ZPAQ-ng

[Русский](readme.md) · English

A Total Commander packer plugin. Browse ZPAQ archives as directories, append changes and recover files from earlier snapshots. **2.00 beta** builds on WCX ZPAQ 1.5.5 and the ZPAQ 7.07 engine. Compatibility with the existing ZPAQ archive format is a project requirement.

**[Download 2.00 beta for Windows x86 and x64](https://github.com/nr084/wcx-zpaq-ng/releases/download/v2.00-beta/ZPAQ-ng-2.00-beta.zip)**

Open the ZIP in Total Commander and confirm installation. Upgrades use the original `zpaq` directory and the filenames `zpaq.wcx` and `zpaq.wcx64`.

![Total Commander displaying the history of Workshop-history.zpaq on the left and the source files on the right](assets/screenshots/history.png)

*Archive history on the left, working directory on the right. Captured in an unregistered copy of Total Commander 11.58.1 x64 using sample data.*

## Appending files and browsing history

In a new profile, appending one file preserves the other entries in the current snapshot. Upgrading honors the existing `KeepDeletedFiles` setting. A value of `1` retains unselected files. With `0`, an update may record them as deleted in the new snapshot. Earlier contents remain available through archive history.

<details>
<summary>Compression, history and extraction settings</summary>

![ZPAQ-ng settings for compression level, worker threads, version display and extraction](assets/screenshots/settings.png)

Under **Archive view**, enable **Show all archive versions** to browse history in a panel. Under **Packing**, choose the compression level and worker count. The dialog displays an estimate of memory use below these controls.

</details>

## Beta test coverage

The plugin and the original zpaq 7.15 CLI took turns creating, updating and extracting archives. Tests on x86 and x64 cover levels 0–5, file replacement, recovery of the first snapshot and SHA-256 content checks. Filename tests include Cyrillic, CJK, Arabic, combining marks and supplementary Unicode characters.

WCX operations run in the foreground in this beta. Compression within a single operation can use multiple worker threads.

## Planned improvements

Data integrity takes priority. Each item has a concrete acceptance test.

| Priority | Improvement | Acceptance test |
| --- | --- | --- |
| 1 · Integrity | Handle cancellation and insufficient disk space during an append | Interrupt writes at several stages. Open the last committed snapshot with the original zpaq and verify its file hashes. |
| 2 · Background work | Give each operation its own settings, progress callback and cancellation state | Pack and extract concurrently. Cancel one operation and verify the other reports its own progress and finishes correctly. |
| 3 · Compatibility | Extend CLI interoperability tests to large, encrypted and multipart archives | Test a file larger than 4 GiB, an incorrect password, a missing volume and retry after restoring it on both architectures. |
| 4 · Names and profiles | Use Unicode for INI access and extend long-path coverage | Load an existing profile from a directory outside the system code page. Verify saved settings and the exact extracted filename. |
| 5 · History | Make the selected snapshot and the effect of an append clear | Locate a file by revision date, recover its content before replacement and distinguish a deletion record from physical erasure. |
| 6 · Settings | Group frequent actions and improve keyboard navigation | Check tab order, labels and button access in Russian and English at Windows display scales from 100% to 200%. |
| 7 · Progress and errors | Distinguish enumeration, data writes and finalization | On cancellation, read failure or disk exhaustion, identify the stage, affected file and status of the last snapshot. |
| 8 · Performance | Select compiler optimization and worker count from measurements | Measure packing time, extraction time, peak memory and archive size separately for documents, binaries and incremental updates. |

## Building

Run `.\build.ps1` in PowerShell on x64 Windows. The build requires internet access, curl, tar and 7-Zip. Before each build the script retrieves the latest stable LLVM release and checks the actual `clang++` version. The installer ZIP is written to `dist`.

## Credits and license

© 2026-12-02 nr084. Original WCX plugin © 2015–2017 Michael Loster (milo1012). ZPAQ by Matt Mahoney.

ZPAQ-ng is freeware. Contributions by nr084 are available under the [MIT license](LICENSE). See [NOTICE](package/NOTICE.txt) for the original components.
