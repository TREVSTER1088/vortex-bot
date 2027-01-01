// Slash commands, registered with Discord at start-up. Raise COMMANDS_VERSION after changing the list.
// default_member_permissions decides who sees a command: 2 kick, 4 ban, 8192 manage messages, 1099511627776 timeout.
// The firmware checks permissions again itself. Option types: 3 text, 4 number, 6 member.
#pragma once
const uint32_t COMMANDS_VERSION = 9;
const char COMMANDS[] = R"JSON([
{"name":"ban","description":"Ban someone from the server","default_member_permissions":"4","options":[
  {"type":6,"name":"user","description":"Who to ban","required":true},
  {"type":3,"name":"reason","description":"Why (shown in the mod log)","max_length":300},
  {"type":4,"name":"delete_days","description":"Also delete their messages from the last 0 to 7 days","min_value":0,"max_value":7}]},
{"name":"unban","description":"Remove a ban","default_member_permissions":"4","options":[
  {"type":3,"name":"user_id","description":"Their user ID (it is in the mod log)","required":true,"max_length":20},
  {"type":3,"name":"reason","description":"Why","max_length":300}]},
{"name":"kick","description":"Kick someone from the server (they can rejoin)","default_member_permissions":"2","options":[
  {"type":6,"name":"user","description":"Who to kick","required":true},
  {"type":3,"name":"reason","description":"Why (shown in the mod log)","max_length":300}]},
{"name":"timeout","description":"Stop someone from chatting for a while","default_member_permissions":"1099511627776","options":[
  {"type":6,"name":"user","description":"Who to time out","required":true},
  {"type":4,"name":"minutes","description":"How long, in minutes (60 = 1 hour, 1440 = 1 day)","required":true,"min_value":1,"max_value":40320},
  {"type":3,"name":"reason","description":"Why (shown in the mod log)","max_length":300}]},
{"name":"untimeout","description":"End a timeout early","default_member_permissions":"1099511627776","options":[
  {"type":6,"name":"user","description":"Who to let chat again","required":true}]},
{"name":"warn","description":"Warn someone in this channel and write it in the mod log","default_member_permissions":"1099511627776","options":[
  {"type":6,"name":"user","description":"Who to warn","required":true},
  {"type":3,"name":"reason","description":"What they did","required":true,"max_length":300}]},
{"name":"clear","description":"Delete the newest messages in this channel","default_member_permissions":"8192","options":[
  {"type":4,"name":"amount","description":"How many (up to 50, not older than 14 days)","required":true,"min_value":1,"max_value":50}]},
{"name":"add","description":"Add someone to this ticket","default_member_permissions":"8192","options":[
  {"type":6,"name":"user","description":"Who to add","required":true}]},
{"name":"remove","description":"Take someone who was added out of this ticket","default_member_permissions":"8192","options":[
  {"type":6,"name":"user","description":"Who to remove","required":true}]},
{"name":"lockdown","description":"Hide every channel and show only Server Locked Down (owner only, needs the passcode)","default_member_permissions":"8"},
{"name":"unlock","description":"End the lockdown and bring every channel back (owner only, needs the passcode)","default_member_permissions":"8"},
{"name":"leaves","description":"See who left the server (owner only, needs the passcode)","default_member_permissions":"8"},
{"name":"rank","description":"See your level and XP, or someone else's","options":[
  {"type":6,"name":"user","description":"Whose rank to see"}]},
{"name":"suggest","description":"Share an idea for our games. Everyone can vote on it","options":[
  {"type":3,"name":"idea","description":"Your idea","required":true,"min_length":5,"max_length":1000}]},
{"name":"invites","description":"See how many people you or someone else invited, and the next reward","options":[
  {"type":6,"name":"user","description":"Whose invites to see"}]},
{"name":"report","description":"Report someone to staff. Only staff can see it","options":[
  {"type":6,"name":"user","description":"Who you are reporting","required":true},
  {"type":3,"name":"reason","description":"What they did","required":true,"min_length":3,"max_length":500},
  {"type":3,"name":"message","description":"Link to the message (right-click or hold it, then Copy Message Link)","max_length":200}]},
{"type":3,"name":"Report Message"},
{"name":"leaderboard","description":"See the 10 most active members"},
{"name":"xp","description":"Give or take away XP (admins only)","default_member_permissions":"8","options":[
  {"type":6,"name":"user","description":"Who","required":true},
  {"type":4,"name":"amount","description":"How much XP (use a minus sign to take it away)","required":true,"min_value":-1000000,"max_value":1000000}]}
])JSON";
