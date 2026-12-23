Discord NX 1.1.0 by Modforge
Chat and voice calls for Discord servers, as an app and as a matching overlay.
Unofficial: not made or approved by Discord.

IT SIGNS IN AS A BOT
Messages and your voice appear under the bot's name. There are no DMs and no friends list.

1. MAKE THE BOT (on a computer, once)
   a. Open https://discord.com/developers/applications and make a new application.
   b. On its Bot page, turn on "Message Content Intent" and save.
   c. On the same page press "Reset Token" and copy the token.
      It is a password. Never show it, post it or paste it in a chat. If it leaks, reset it.
   d. Copy the Application ID from the General Information page, put it in this address in place
      of APP_ID, open the address and pick your server:
      https://discord.com/oauth2/authorize?client_id=APP_ID&scope=bot&permissions=36801536
      That asks for: View Channels, Send Messages, Attach Files, Read Message History, Connect,
      Speak, Use Voice Activity. Nothing else.
      Private channels also need the bot, or its role, added to them.

2. COPY THE FILES
   a. Copy the folders atmosphere, config and switch to the root of the SD card and merge them.
   b. Make a text file with only the token in it and save it as config/discordnx/token.txt.
   The overlay needs Ultrahand or Tesla Menu.

3. USE IT
   App: open Discord NX from the Homebrew Menu.
   Overlay: open your overlay menu in a game and pick Discord NX.
   Either one starts the background part, which keeps a call running after you close it.
   It does not start with the console, so open the app or overlay once after each restart.

   A  open, write         Y  send a screenshot (in a chat)
   B  back                -  microphone on or off during a call
   +  send (overlay keyboard)
   L and R  jump in lists, or flip pages in a big call

   In a call you see everyone's picture. A green ring means that person is talking, a red badge
   means muted. The pictures come straight from Discord.

   To talk, plug a headset with a microphone into the headphone jack. Bluetooth headsets have no
   microphone on the Switch. In a game, turn the sound of the call up or down on the call page.

UPDATES
   Coming from 1.0.1: open Discord NX and choose the update on the first page.
   Coming from 1.0.0: copy the three folders over the old ones by hand once, then restart the Switch.
   After that, Discord NX looks for a new release on github.com/modforgeyt/DiscordNX when you open it,
   at most once a day. If there is one, choose "Update to ..." on the first page (not during a call),
   then "Close to finish the update", and open it again. The Switch doesn't need a restart.
   A download that is cut off or changed is refused, and the old version stays. token.txt isn't touched.
   Keep the files in the folders they came in, or updates won't find them.

IF IT CRASHES
   Open Discord NX again and choose "Get the log files" (also in Settings). It shows a QR code.
   Scan it with a phone on the same Wi-Fi and you get one text file with the logs and the system's
   crash reports about Discord NX. It works only while that page is open, for at most 10 minutes.
   The token, messages and memory dumps are left out. Anyone who gets the file can read the rest,
   such as error lines and times, so send it only to whoever helps you.

GOOD TO KNOW
   - Screen sharing: Discord gives bots no way to do it. The screenshot button is the closest.
   - Calls are end-to-end encrypted with Discord's own library, as Discord requires.
   - The background part takes about 4.5 MB of system memory. If it won't start, lower the overlay
     memory in Ultrahand's settings or turn off another background tool, then restart.
   - Stage channels, threads and forums aren't shown.
   - config/discordnx/log.txt helps to find problems. The token is never written to it.
   - To remove everything, delete atmosphere/contents/4200000000D15C0D, switch/discordnx,
     switch/.overlays/discordnx.ovl and config/discordnx.

LICENSES
   See the licenses folder in config/discordnx. Discord NX is under the GNU GPL,
   version 3. The source code comes in discordnx-1.1.0-source.tar.gz.
