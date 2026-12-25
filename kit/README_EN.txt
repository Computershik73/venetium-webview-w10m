VENETIUM FOR WINDOWS 10 MOBILE APPS - for build 10.0.15254.603
Version 7
Instructions corrected on 25 December 2026. They used to say that signature checks in the bootloader need not be
disabled. That was wrong and could leave a phone unable to start: see WHAT YOU NEED, item 2.
The patches are by Computershik. Telegram channel: https://t.me/cmplog

WHAT IT DOES
  1. Web pages inside apps (WebView) are shown by a modern engine, Venetium (Chromium 150), instead of EdgeHTML.
  2. Web apps (PWAs and other apps that are websites) open in it entirely.
  3. The sign-in window for Google and other accounts uses it too, instead of the old Internet Explorer. So does the
     sign-in page for a Microsoft account.
  4. A Google account can be added again, both in Windows Mail and in the phone's Settings.
  The Edge browser is not changed.

WHAT HAS BEEN TESTED
  On an HP Elite x3 (Windows 10 Mobile 10.0.15254.603):
    - installing with this kit (versions 1 and 3 to 6), the sign-in window, adding a Google account in Mail (version 1);
    - a Google account added in the phone's Settings: its mail and contacts work (version 6);
    - web apps open on the new engine (version 3) and leave room for the pull-out navigation bar (version 4);
    - signing in to a Microsoft account (version 4).
  On a Lumia 950 XL with modified firmware:
    - the Mail change: a Google account can be added and its mail arrives.
  Not tested on a phone yet:
    - the calendar of a Google account;
    - the installer itself changing Mail.
  The kit has not been run on a Lumia with ordinary firmware yet.
  This changes the phone's system files: you do it at your own risk. Save everything important from the phone first.

WHAT YOU NEED
  1. A phone with Windows 10 Mobile build 10.0.15254.603
     (on the phone: Settings - System - About - OS build).
  2. Root Access enabled.
     The kit needs a modified ci.dll: it lets system DLLs not signed by Microsoft load (ours are signed with our own
     certificate). But ci.dll alone is not enough: the phone's bootloader must accept modified files as well.
     WPInternals changes both.
     DO NOT REPLACE ci.dll BY HAND: with an ordinary bootloader the phone will no longer start.
     Lumia: the bootloader is unlocked with WPInternals, and Root Access is enabled there too.
     HP Elite x3 and others: WPInternals does not support them. The kit is only for a phone that already has the same
     modified ci.dll and starts with it.
     The installer checks only ci.dll: if it is not the modified one, it says so and writes nothing.
  3. About 270 MB free on the system partition, MainOS. The installer checks this too.
  4. For the Mail change, its latest phone version, 16006.11001.20116.0. Update Mail in the phone's app store first.
     If the version is different, the installer skips Mail, says so, and installs the rest. After updating Mail you can
     run install.cmd again.
     After a reset, the phone often has only a tile instead of Mail: install the app itself first.
  5. A PC with Windows 10 or 11 and a cable. Charge the phone to at least half.

INSTALLING
  1. Extract the whole archive to an ordinary folder on the PC. Do not delete it afterwards: copies of the replaced
     files are saved there (the backup folder) and are needed for uninstalling.
  2. Connect the phone and switch it to Mass Storage mode (on a Lumia, with WPInternals).
     A drive named MainOS should appear in This PC. If Windows offers to format it, refuse.
  3. Double-click install.cmd and allow it to run as administrator.
     If a blue "Windows protected your PC" window appears, choose More info, then Run anyway.
  4. Read what will be done and press Enter. Wait for the green word "Done". Do not disconnect the phone.
  5. Eject the drive with Safely Remove Hardware, then hold the power button for about 10 seconds,
     until the phone restarts.
  Earlier versions do not have to be removed first: install over them in the same way.

CHECKING
  Mail: Settings - Manage accounts - Add account - Google.
  Web apps: open any of them. You will probably have to sign in to it again: the old engine's data is not carried over.
  Microsoft account: Settings - Accounts - Add.
  Google account without Mail: also in Settings, among the accounts. If it ends with an error, write down the code
  (0x...) and the word after it: they tell at which step it stopped and why.
  Navigation bar: pull it out and put it away in a web app; the page should shrink and grow back.
  The first page inside an app takes longer to open than usual: the engine is starting.

UNDOING IT
  Switch the phone to Mass Storage again and run uninstall.cmd from the same folder. It puts all of Microsoft's files
  back and removes the engine. Also do this before you disable Root Access, before you update Windows and before you
  restore the original bootloader.

IF SOMETHING GOES WRONG
  If you see a red "ERROR", read it: it says what to do. In most cases the phone has not been changed.
  If writing was interrupted, run install.cmd or uninstall.cmd again from the same folder.
  If the phone does not work as it did before, run uninstall.cmd.
  To show someone what happened: repeat the error on the phone, note the time, switch the phone to Mass Storage and run
  collect_logs.cmd. An archive named logs_....zip appears beside it. It holds the addresses of pages you opened and the
  names of your apps, but no passwords or mail. Give it only to the person helping you; do not publish it.

GOOD TO KNOW
  - Web apps on the new engine have no notifications, camera, microphone or background music. Links to other sites open
    in the phone's browser.
  - If an app closes twice in a row before it shows a page, it goes back to EdgeHTML by itself for a day.
  - To put one web app back on EdgeHTML, create the file Windows\System32\Venetium\edgehtml-apps.txt on MainOS and write
    the package's name in it (Identity Name in AppxManifest.xml), one to a line.
  - Apps whose pages are inside the app itself (HTML apps, and the frame of the Microsoft sign-in window), the Edge
    browser and sign-in inside Windows Phone 8 apps stay on Microsoft's engine.
  - Only adding a Google account is fixed: the phone asks a Microsoft server that no longer exists for the addresses of
    the mail servers, and for Google the kit supplies them. Yahoo, iCloud and others work as they did before.
  - When a Google account is added in Settings, Google also asks for access to your name and picture, and asks for your
    consent every time. That is intended: without the name and a new consent the phone cannot add the account.
    Tick every permission it asks about: without them mail, contacts or the calendar will not work.
  - An update of Mail brings Microsoft's file back; run install.cmd again.
  - Google sometimes refuses sign-in from windows inside apps.
  - If an app shows several pages at once, the first one gets Venetium and the others get EdgeHTML.
  - JavaScript inside apps is slower than in the browser: Windows does not let apps speed it up.
  - On phones with 1 GB of memory, heavy pages may close the app.
  - The engine keeps logs in each app's folder, webview-trace.log, webauth-trace.log and webapp-trace.log. They stay on
    the phone and are not sent anywhere. They may hold page addresses and data that a page exchanges with the app.

WHAT CHANGES ON THE PHONE (if you are curious)
  Registry: one value is added, WWAInject in HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion\
  Image File Execution Options\wwahost.exe. Windows uses it to load VenetiumWebApps.dll into web apps. Do not delete that
  DLL by hand while the value is there: no HTML app would start. uninstall.cmd removes both. A copy of the SOFTWARE
  registry file stays on the PC in the backup folder.
  MainOS, Windows\System32: EdgeManager.dll and Wabapis.dll are replaced; Microsoft's files stay beside them as
  EdgeManagerMs.dll and WabapisMs.dll; a Venetium folder with the engine is added. Some bytes are changed in
  InternetMail.dll (Google's mail servers).
  Data, Programs\WindowsApps: some bytes are changed in Mail's HxComm.dll.
  This archive has no Microsoft files: the installer changes the ones already on the phone.

LICENCE
  The kit and Venetium for Windows 10 Mobile are under GPL-3.0, see LICENSE.txt. Source:
    the patches and this kit: https://github.com/Computershik73/venetium-webview-w10m
    the engine: https://github.com/Computershik73/venetium-w10m
  Chromium and its parts are under their own licences (BSD and others).
