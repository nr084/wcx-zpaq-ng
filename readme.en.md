# ZPAQ-ng 2.00 beta

[Русский](readme.md) · English

A Total Commander packer plugin based on WCX ZPAQ 1.5.5 and the ZPAQ 7.07 engine. The project preserves the ZPAQ archive format and targets interoperability with the original command-line archiver.

Open the release ZIP in Total Commander to install. The package uses the original plugin directory and filenames, zpaq.wcx for x86 and zpaq.wcx64 for x64. WCX operations run in the foreground in this beta. Compression can still use multiple worker threads.

[Download the 2.00 beta installer ZIP](https://github.com/nr084/wcx-zpaq-ng/releases/download/v2.00-beta/ZPAQ-ng-2.00-beta.zip)

![Browsing an archive in the Total Commander trial](assets/screenshots/archive.jpg)

New profiles preserve unselected entries when appending files. An existing KeepDeletedFiles setting is honored on upgrade. Set it to 1 to retain unselected files in the latest snapshot. With 0, an update may record deletions. Earlier snapshots remain available.

Interoperability tests use the original zpaq 7.15 CLI across levels 0–5, appends, replacements, older snapshots and Unicode filenames. Building requires PowerShell, internet access, curl, tar and 7-Zip.

Run build.ps1 in PowerShell on x64 Windows to build both plugins. Each build checks the latest stable LLVM release and verifies the actual Clang version before compilation. The installer ZIP is written to dist.

© 2026-12-02 nr084. Original WCX plugin © 2015–2017 Michael Loster (milo1012). ZPAQ by Matt Mahoney.
ZPAQ-ng is freeware. Contributions by nr084 are available under the [MIT license](LICENSE). See [NOTICE](package/NOTICE.txt) for the original components.
