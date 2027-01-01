# Vortex Bot

A Discord bot that runs on an ESP32 microcontroller instead of a server. I run it for Vortex Studios, my Roblox game studio's Discord. The board connects to Discord's gateway over Wi-Fi and handles the server by itself.

## What it does

- **Tickets**: open, claim, unclaim, hand over and close, add or remove people, and reminders when nobody has claimed one
- **Moderation**: `/ban`, `/unban`, `/kick`, `/timeout`, `/untimeout`, `/warn`, `/clear`
- **Lockdown and raid protection**: `/lockdown` and `/unlock` with a passcode (only its hash is stored), plus an automatic lock when a raid starts
- **Applications**: developer and moderator forms with staff review
- **Community**: welcome messages, levels and XP, invite tracking, reports
- **Team tools**: a roadmap with task assigning, and a work log
- **Answers**: a small word matcher on the board answers common questions, with no paid AI service
- **Dashboard**: a private web page showing the bot's status, with a phone alert if the board goes offline

## How it is built

| Folder | What is in it |
| --- | --- |
| `TicketBot/` | The ESP32 firmware (Arduino C++) |
| `dashboard/` | The status dashboard (Cloudflare Worker with a D1 database) |
| `server-setup/` | Node scripts that build the Discord server's channels, roles and permissions |

The firmware uses ArduinoJson, WebSockets and LiquidCrystal_I2C. It is built for an ESP32-WROOM-32 with `arduino-cli`, board `esp32:esp32:esp32`.

## About this copy

This is a portfolio copy of the code. IDs are placeholders and the raid limits are example values. Tokens, passwords and keys are not in the code: the bot's settings are stored on the board, and the dashboard's are Cloudflare secrets.

Built with help from Claude.