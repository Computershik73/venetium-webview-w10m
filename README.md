# venetium-webview-w10m

*[Русский](README.ru.md)*

**A modern web engine for the apps of Windows 10 Mobile.** Pages inside apps, web apps (PWAs) and the account sign-in window are
drawn by [Venetium](https://github.com/Computershik73/venetium-w10m) (Chromium 150) instead of EdgeHTML of 2017 and Internet
Explorer. It also makes it possible to add a Google account to the phone again.

> **Status: works, early.** For Windows 10 Mobile 10.0.15254.603 (32-bit ARM). Tested on an HP Elite x3: the sign-in window, web
> apps, a Microsoft account, a Google account in Mail and in Settings (mail and contacts). Not run on a Lumia with ordinary
> firmware yet, and the calendar of a Google account is not tested. It changes system files: you do it at your own risk.

This repository is the source code. It has no ready archive and none of Microsoft's files.

## What it does

- **Pages inside apps.** Every app that shows a web page through the system `WebView` gets Chromium 150, without any change to the
  app itself.
- **Web apps.** Apps that are websites open on the new engine entirely, and leave room for the pull-out navigation bar.
- **Sign-in.** The window for Google, Microsoft and other accounts uses the same engine.
- **Google accounts.** The phone asks a Microsoft server for the addresses of mail servers, and that server no longer exists. For
  Google the addresses are now supplied on the phone, both in Mail and in Settings.

The Edge browser itself is not changed.

## How it works

Everything happens in the phone's own files, on the MainOS partition. Microsoft's versions stay beside ours, and the uninstaller
puts them back.

| On the phone | What happens to it | Source |
|---|---|---|
| `EdgeManager.dll` | Windows asks it for every `WebView`. Ours gives the page to Venetium, and everything it cannot do to Microsoft's, which is renamed to `EdgeManagerMs.dll` | [`webview/edgemanager`](webview/edgemanager) |
| `Wabapis.dll` | the sign-in window (`WebAuthenticationBroker`). Ours shows the page in a `WebView`; Microsoft's stays as `WabapisMs.dll` | [`webview/webauth`](webview/webauth) |
| `VenetiumWebApps.dll` | new. `WWAHost.exe`, which runs web apps, loads it because of one registry value, `WWAInject` | [`webview/wwahost`](webview/wwahost) |
| `Venetium\` | new. The engine | [venetium-w10m](https://github.com/Computershik73/venetium-w10m), see below |
| `InternetMail.dll` | a few bytes changed: Google's mail servers for accounts in Settings | [`kit/make_internetmail.py`](kit/make_internetmail.py) |
| `HxComm.dll` of Mail 16006.11001 | a few bytes changed: the same for Mail | [`kit/mail/patch_hxcomm.py`](kit/mail/patch_hxcomm.py) |

If an app closes twice in a row before it shows a page, it goes back to EdgeHTML by itself for a day.

## What is not here

- **The engine.** Its side of these functions, the section "WebView" of
  [`venetium_w10m_capi.h`](engine/venetium_w10m/capi/venetium_w10m_capi.h), is not in the published venetium-w10m yet. Until it
  is, the DLLs and the patches can be built from here, but not a complete kit.
- **Microsoft's files.** The two patches are stored as byte differences in [`kit/patches`](kit/patches). So that uninstalling gives back
  exactly the same files, the previous bytes of those places are kept there too, the digital signatures among them.

## Building

You need Git Bash, Visual Studio 2022 with "MSVC v143 ARM build tools" (14.44 is the last version that has them), the Windows SDK
10.0.22621 and the libraries of 10.0.14393, the WDK (its test certificates), and Python 3 with `cryptography`.

```
cd kit
bash build_dlls.sh
python make_kit.py --engine FOLDER --zip
```

`build_dlls.sh` makes the three DLLs in `kit/bin` in half a minute. `make_kit.py` signs them, adds the engine from `FOLDER` and
puts together the archive a user unpacks and starts with `install.cmd`.

`kit/patches` is ready. After a change to one of the patch scripts, put the phone's `HxComm.dll` and `InternetMail.dll` into
`kit/microsoft` and run `python make_patches.py`. It and the tests also need `keystone-engine`, `capstone` and `unicorn`.

### Tests

They run the phone's own code in an emulator on the PC, without any request to the network. The files come from your phone, into
`kit/microsoft`:

| Test | What it checks | Files |
|---|---|---|
| `kit/mail/test_hxcomm.py` | Mail fills in Google's servers and does everything else as before | `HxComm.dll` |
| `kit/test/internetmail_chain.py` | the whole path of the question "which mail servers has this address" | `InternetMail.dll`, `synccontroller.dll`, `AccountsRt.dll` |
| `kit/test/account_page.py` | Settings accept Google's answer | `AccountsControlUI.dll`, `Windows.Web.dll`, and our `Wabapis.dll` |

## Installing

A phone with build 10.0.15254.603 is needed, and a changed `ci.dll` that lets it load system files not signed by Microsoft. `ci.dll`
alone is not enough: the phone's bootloader must accept modified files as well. On a Lumia, WPinternals changes both when it enables
Root Access. **Do not replace `ci.dll` by hand:** with an ordinary bootloader the phone will no longer start. The kit's own
instructions are [`kit/README_EN.txt`](kit/README_EN.txt).

`setup.ps1` checks the build, `ci.dll`, free space and every file before it writes anything, and keeps copies of what it replaces on
the PC.

## Layout

| Folder | What is there |
|---|---|
| `webview` | the three DLLs, C++ and a little ARM64 assembly |
| `engine` | the engine's C header that `webview` calls |
| `kit` | building, signing, the installer, the instructions for users |
| `kit/mail`, `kit/patches` | the Google changes |
| `kit/test` | the tests and their ARM emulator |

By Computershik, Telegram channel [t.me/cmplog](https://t.me/cmplog) (in Russian). Written with the help of Claude.
Licence: [GPL-3.0](LICENSE).
