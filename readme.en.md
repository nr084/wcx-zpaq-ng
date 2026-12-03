# ZPAQ-ng — a modern ZPAQ packer plugin for Total Commander (x86 and x64)

[Русский](readme.md) · English · [Project website](https://nr084.github.io/wcx-zpaq-ng/en.html)

A Total Commander packer plugin. Browse ZPAQ archives as directories, append changes and recover files from earlier snapshots. The classic engine in **2.13** is based on libzpaq **7.15**. The previous **2.00** release inherited libzpaq 7.06f from WCX ZPAQ 1.5.5. Compatibility with the existing ZPAQ archive format is a project requirement.

## Download and install

1. Download [ZPAQ-ng-2.13.zip](https://github.com/nr084/wcx-zpaq-ng/releases/download/v2.13/ZPAQ-ng-2.13.zip). The ZIP includes both x86 and x64 plugins.
2. In either Total Commander panel, browse to your downloads folder, select the ZIP and press **Enter**.
3. Confirm installation. When upgrading, select the directory containing your existing ZPAQ plugin.
4. To check the installation, select a `.zpaq` file in a panel and press **Enter**. Its contents will open in that panel.

The ZIP includes English (GUIDE.en.txt) and Russian (GUIDE.ru.txt) user guides with a worked example of restoring an earlier revision, an explanation of cancellation and the release history.

![Total Commander displaying the history of Workshop-history.zpaq on the left and the source files on the right](assets/screenshots/history.png)

*Archive history on the left, working directory on the right. Captured in an unregistered copy of Total Commander 11.58.1 x64 using sample data.*

## Appending files and browsing history

In a new profile, appending one file preserves the other entries in the current snapshot. Upgrading honors the existing `KeepDeletedFiles` setting. A value of `1` retains unselected files. With `0`, an update may record them as deleted in the new snapshot. Earlier contents remain available through archive history.

<details>
<summary>Compression, history and extraction settings</summary>

![ZPAQ-ng settings for compression level, worker threads, version display and extraction](assets/screenshots/settings.png)

Under **History**, enable **Show all archive versions** to browse history in a panel. Under **Archive**, choose the compression level and worker count. The dialog displays an estimate of memory use below these controls.

![About ZPAQ-ng showing the plugin version, compiler, build date and project homepage](assets/screenshots/about.png)

</details>

## Changes since WCX ZPAQ 1.5.5

| Area | What's new in 2.00 |
| --- | --- |
| Appending files | A fresh profile keeps unselected files in the current snapshot. If a write fails, the plugin reports the error and the previous snapshot remains accessible. |
| Progress and cancellation | Progress shows the file being collected and advances as fragments of a large file are read. In a fresh profile, cancellation discards the current update. Cancellation is checked before the new snapshot is committed. Each operation has its own progress callback. |
| Settings | Archive, history and advanced options have dedicated groups. Dialogs at different font sizes share a common template. |
| Unicode | Settings use the Windows Unicode API. Custom labels in a shared ANSI profile can travel between systems with different code pages. |
| History and volumes | Volume number detection and the conversion of UTC snapshot timestamps to local panel time have been corrected. |

## Version 2.00 test coverage

The plugin and the original zpaq 7.15 CLI took turns creating, updating and extracting archives. Tests on x86 and x64 cover levels 0–5, file replacement, recovery of the first snapshot and SHA-256 content checks. Filename tests include Cyrillic, CJK, Arabic, combining marks and supplementary Unicode characters.

Total Commander can pack and unpack in the background. Operations on different archives can run concurrently. If another plugin operation is already using an archive, an attempt to modify it returns an open error. Retry once the first operation finishes.

## Version history

| Version | Changes |
| --- | --- |
| 2.13 | Fixed a crash when opening an archive with the merged history view enabled and deleted entries hidden. |
| 2.12 | During background packing, the plugin reports a name when the file changes. During batch extraction it reports bytes and percentage without repeating file names. |
| 2.11 | If a packing worker cannot start, the plugin joins the workers already running. The encoder and method are saved together. The method 6 tooltip appears only for zpaqfranz. All five language sections have been completed. |
| 2.10 | When packing, select ZPAQ 7.15 (default) or zpaqfranz 66.1. Only zpaqfranz offers method 6 (m4.5) with additional contexts. Levels 0-5 are available with both encoders. Both modes use the same ZPAQ decoder and support appending to archives. |
| 2.00 | Total byte progress during background packing and extraction. Improved I/O error handling and password cancellation. The About dialog shows the compiler, build date and GitHub homepage. |
| 2.00 beta 4 | Progress updates while reading large files and faster cancellation during compression. Content-based ZPAQ detection. The ZIP now includes a Russian user guide and release history. |
| 2.00 beta 3 | Background packing and extraction, with protection against conflicting writes. Package revision r1 updated the notices. |
| 2.00 beta 2 | Revised settings, Unicode profiles, volume detection and timestamp display. Cancellation is checked before a snapshot is committed. |
| 2.00 beta | First ZPAQ-ng release for x86 and x64. Fresh profiles preserve unselected entries when appending files. |
| 1.5.5 | Original WCX plugin by Michael Loster, the starting point for ZPAQ-ng. |

## Credits and license

© 2026-12-02 nr084. Original WCX plugin © 2015–2017 Michael Loster (milo1012). ZPAQ by Matt Mahoney.

zpaqfranz encoder © 2022–2025 Franco Corbelli. [MIT license](https://github.com/fcorbelli/zpaqfranz/blob/66.1/LICENSE).

ZPAQ-ng is freeware. Contributions by nr084 are available under the [MIT license](LICENSE). See [NOTICE](package/NOTICE.txt) for the original components.
