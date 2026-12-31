Protector of Earth Recomp - launcher
=====================================

An unofficial native PC port of Ben 10: Protector of Earth (PlayStation 2).
The launcher installs it with the files of YOUR OWN copy of the game.

You need
--------
- Windows 10 or 11, 64-bit, with an internet connection for the setup.
- Your disc of Ben 10: Protector of Earth, USA version (SLUS-21661), as a
  .iso image (a dump of your own disc). Other regions are not supported.
- About 4 GB of free disk space.
- A graphics card with Vulkan 1.3 drivers.
- A processor with AVX2 (most from 2015 on).

How to install
--------------
1. Unzip this folder anywhere and start ben10_launcher.exe.
2. The game installs into the launcher's folder unless you press
   "Change..." next to "Install folder" and choose another one (for
   example C:\Games\Ben10).
3. Press "Choose .iso..." and pick your disc image. The launcher checks it
   and copies the game's files into the "game" folder.
4. Press "Install". The launcher downloads the game's program (about
   19 MB) and checks it. If the connection is lost, press it again: it
   goes on where it stopped.
5. Press "Play".

The first start uses widescreen, 60 fps, 3x resolution (1920x1344) with
anti-aliasing and borderless fullscreen (F11 for a window). Change them
inside the game: "PC Settings" in the pause and options menus (saved in
ben10_poe.ini in the install folder; delete that file to get the first
settings back).

Folders (inside the install folder)
-----------------------------------
game\saves   your saves (memory cards); keep a copy before updating.
             mc0-previous there is each save as it was before the last
             time the game saved: to go back, close the game and copy
             its folder into mc0
logs         one log per game session, and setup.log
reports      the bug reports you sent
program      the game's program
source       only on the Development channel: the port's source and build

Updates
-------
The launcher tells you when a new version is out: press "Update now" and
it installs it. If something goes wrong, the version you had stays. If
your game was built on your PC (versions before 0.1.3), the update brings
the ready-made one. Only when a
version needs a newer launcher does it say so: then download the new
launcher from the releases page, unzip it over this folder, start it and
press "Install". Your saves and the game's files are always kept. Choosing another install folder in
"Options" moves nothing: to move an install, move its folder, then
choose it there.

The "Development" channel (Options) has the newest changes and builds them
on your computer: it installs Git, Python and Visual Studio 2022 Build
Tools and needs about 20 GB, a short install path, and 20 to 60 minutes
the first time.

Problems
--------
If an antivirus removes ben10_poe.exe from the "program" folder, restore
it there, or press "Install again" in "Options".
Press "Report a bug" (next to "Logs folder"; in "Options" before the
game is installed), choose the session where it happened and say what
you saw. The report goes to the project's private Discord channel with
that session's log, your settings and your Windows version. Your user
folder in them is replaced by %USERPROFILE%, and nothing from the game
disc is sent. A copy of each report stays in the "reports" folder. If
sending fails, send that folder's files by hand.
Only logs as the game wrote them can be sent: when a session ends the
launcher seals its log (closing the launcher while you play only hides
it until the game closes). A log changed afterwards cannot be sent.
If the launcher itself has to close, it says why and writes
launcher-crash.txt next to it: send that file to the address below.
If the setup itself failed, send logs\setup.log with a description here:
https://github.com/zanettevini/ProtectorOfEarth-Recomp/issues

Ben 10 and Protector of Earth belong to their owners. This project is not
affiliated with them. The game's levels, models, sound and other files are
not included: they come from your own disc.
