# AGMM for VCV Rack 2 — Manual Installation (All Platforms)

This guide explains how to manually install **AGMM** on Windows, macOS, and Linux using the release packages published on GitHub.

**Official downloads:** <https://github.com/andreaspf8585/AGMM/releases>

## 1. Download the correct release

1. Open the [AGMM Releases page](https://github.com/andreaspf8585/AGMM/releases).
2. Open the latest release.
3. Expand **Assets** and download the package matching your operating system and CPU architecture.

Choose the matching build:

| Platform | Release build |
|---|---|
| Windows 64-bit | Windows x64 |
| macOS with Apple Silicon (M1/M2/M3/M4, etc.) | macOS ARM64 |
| macOS with an Intel processor | macOS x64 |
| Linux 64-bit | Linux x64 |

Do not download a package for a different operating system or processor architecture. If the release offers a `.vcvplugin` package for your platform, you can install it using the VCV Rack plugin manager or the manual package method described below. If the release provides a ZIP/archive containing the plugin folder, use the extracted-folder method.

## 2. Find the VCV Rack 2 user folder

The easiest method on all platforms is to open VCV Rack and select:

**Help → Open user folder**

This opens the folder where Rack stores user data and plugins. Inside it, locate the platform-specific plugins directory shown below.

### Windows

Plugin folder:

```text
%LOCALAPPDATA%\Rack2\plugins-win-x64\
```

You can paste this path into the File Explorer address bar:

```text
%LOCALAPPDATA%\Rack2\plugins-win-x64
```

### macOS

**Apple Silicon (ARM64):**

```text
~/Library/Application Support/Rack2/plugins-mac-arm64/
```

**Intel (x64):**

```text
~/Library/Application Support/Rack2/plugins-mac-x64/
```

In Finder, choose **Go → Go to Folder…** and paste the appropriate path.

### Linux

For a standard VCV Rack 2 installation:

```text
~/.local/share/Rack2/plugins/
```

If your Rack installation uses a different user-data location, use **Help → Open user folder** and locate its `plugins` directory.

If the relevant plugins directory does not exist, create it.

## 3. Install AGMM

First, **quit VCV Rack completely**.

### Method A — The release contains a `.vcvplugin` file

A `.vcvplugin` file is a packaged plugin archive.

1. Locate the downloaded AGMM `.vcvplugin` file.
2. Open VCV Rack and use **Library → Plugin Manager** to install it, if the package is available through the manager.
3. For manual installation, a `.vcvplugin` package can be extracted as a ZIP archive. If using an archive utility, extract it and place the resulting AGMM plugin folder in the platform-specific plugins directory from Step 2.
4. Restart Rack.

If your archive utility does not recognize the extension, make a copy of the file and rename the copy from `.vcvplugin` to `.zip`, then extract that copy. Do not rename or modify the original release file.

### Method B — The release contains a ZIP or other archive with the plugin folder

1. Locate the downloaded archive.
2. Extract it.
3. Open the extracted contents and find the actual **AGMM** plugin folder — the folder containing `plugin.json` and the plugin binary/resources.
4. Copy that AGMM folder into the correct plugins directory from Step 2.
5. Restart Rack.

**Important:** The `plugin.json` file must be directly inside the AGMM folder, not buried in an extra nested directory.

The resulting folder layout should look similar to this:

```text
plugins-.../
└── AGMM/
    ├── plugin.json
    ├── plugin binary
    └── res/
```

The exact binary filename and contents vary by platform and release. Do not rename the plugin binary or the AGMM folder.

## 4. Start Rack and verify the installation

1. Start VCV Rack 2.
2. Right-click an empty area of the rack to open the module browser.
3. Search for **AGMM** or for one of the modules included in the plugin.
4. Select a module to add it to your rack.

## 5. Troubleshooting

### AGMM does not appear in the module browser

- Confirm that you downloaded the correct operating-system and CPU-architecture build.
- Confirm that the AGMM folder is inside the correct plugins directory.
- Check that `plugin.json` is directly inside the AGMM folder.
- Make sure Rack was fully closed while you copied the files.
- Restart Rack and check its log for plugin-loading errors.

### The plugin is built for a different architecture

Use the matching build: Windows x64, macOS ARM64, macOS x64, or Linux x64. An Intel Mac build will not work as a native Apple Silicon build, and vice versa, unless you use a compatible translation environment.

### macOS blocks the plugin

First verify that the package was downloaded from the official AGMM Releases page. If macOS reports that the plugin cannot be verified or opened, check the Rack log for the actual loading error. Do not bypass macOS security warnings unless you understand and trust the source of the file.

### Linux reports missing libraries or dependencies

Make sure you downloaded the Linux build and are using a compatible Linux distribution and Rack version. Check the Rack log and the terminal output for the missing library or dependency name.

### Still having problems?

Open an issue on the [AGMM GitHub repository](https://github.com/andreaspf8585/AGMM/issues) and include:

- Your operating system and version.
- Your CPU architecture.
- Your VCV Rack version.
- The exact release asset you downloaded.
- The relevant error from the Rack log.

---

**Project:** <https://github.com/andreaspf8585/AGMM>  
**Releases:** <https://github.com/andreaspf8585/AGMM/releases>  
**Issues:** <https://github.com/andreaspf8585/AGMM/issues>

*This guide covers manual installation of AGMM release packages for Windows, macOS, and Linux. Always use the package built for your platform and architecture.*
