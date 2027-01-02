# Server configuration settings

Below is an explanation of the server settings commonly found in the `server.cfg` file.

## Commands

### `map`

`map obj/obj_team2` starts a map. A training set after a `$` puts everyone's spawns in one part of it, for 1v1, and takes the map's doors away: `map obj/obj_team2$vents`. The maps are the game's own, so players need no download, and the names work in `sv_maplist` and in map votes too.

- `obj/obj_team2` (V2): `$main`, `$flag`, `$vents`, `$downladder`, `$alpha`, `$cr`
- `obj/obj_team4` (The Bridge): `$downhotel`

### `swapteams`

Puts the allies on the axis' side and the axis on the allies', players and bots alike, and restarts the map: the match starts over. Spectators stay spectators. Only for the server's console and rcon.

## Variables

### `dmflags`

This variable is bit-based, meaning multiple flags can be combined.

Use `bitset dmflags n` to set individual flags, where `n` matches a value from the table below.

The following are valid values across all games:

|Bit  |Description
|-----|-----------
|0    |Disable health item
|2    |Make weapons stay when picked up
|3    |Prevent fall damage
|5    |Kill the player when it reaches a `trigger_changelevel` trigger
|14   |Infinite ammo
|22   |Disable rifle
|23   |Disable sniper
|24   |Disable submachine gun
|25   |Disable machine gun
|26   |Disable rocket
|27   |Disable shotgun
|28   |Disable landmine

The following are valid values across **Spearhead** and **Breakthrough**:
|Bit  |Description
|-----|-----------
|18   |Allow lean while moving
|19   |Allow old Sniper
|20   |Use shotgun for axis instead of the kar98 mortar

The following are valid values on **Breakthrough**:
|Bit  |Description
|-----|-----------
|21   |Always allow landmines

Example:
```
bitset dmflags 3
bitset dmflags 18
```
This sets the `dmflags` to prevent fall damage and allow leaning while moving.

### `fraglimit`

This sets the elapsed time at which the game ends, the winner being the player with the highest score at that time. Defaults to `0`.

### `g_allowjointime`

In round and objective matches, this is the maximum time at which a player can join a team without being put in spectator. Defaults to `30`.

### `g_door_reopen_blocked`

Automatically reopens the door from the opposite side when blocked. Defaults to `0` (`1` in OpenMoHAA).

### `g_emptywhip`

If enabled, a player can hit with a pistol after its last bullet, until the new clip is in. The reload starts over after the hit. Defaults to `1`. `0` is as in the original game, where the reload that follows the last bullet has to end first.

Allied Assault only. It's for the game's own `global/mike_torso.st`; a pk3 with another is used as it is. A change counts from the next map or round on.

### `g_forceteamspectate`

Forces players to only be able to spectate behind their own team. Defaults to `1`.

### `g_gametype`

The game mode to use. The following values are accepted:

|Value |Name
|------|--------------------------
|1     |Free for All
|2     |Team deathmatch
|3     |Round-based match
|4     |Objective
|5     |Tug-of-War (Spearhead)
|6     |Liberation (Breakthrough)

### `g_healthdrop`

- `0`: Players don't drop an health pack when killed
- `1` (the default): Players drop an health pack when killed

### `g_inactivekick`

The time in second after which an inactive player gets kicked. Defaults to `900`

### `g_inactivespectate`

The time in second after which an inactive player gets moved into spectator. Defaults to `60`

### `g_password`

Make the server joinable only with a password. By default, no password is set.

### `g_playeranim_legs_continous`

If enabled, the legs animation continues from its current time between animations instead of restarting. Defaults to `0` (`1` in OpenMoHAA).

This prevents some tricks such as `ghost walking` where a player rapidly switch weapons to avoid emitting footsteps sounds.

### `g_playerStacking`

If enabled, a player can stand on another player's head without being pushed off. Defaults to `1` (`0` in OpenMoHAA).

### `g_quickunderhand`

If enabled, an underhand grenade (secondary attack) is thrown after half a second at the earliest, its own shortest time. Defaults to `1`. `0` is as in the original game, where it waits for the overhand one's 0.6 seconds. A grenade thrown sooner flies less far.

Allied Assault only. It's for the game's own `global/mike_torso.st`; a pk3 with another is used as it is. A change counts from the next map or round on.

### `g_reloadswitch`

If enabled, a player who switches weapons during the reload of a sniper rifle or the shotgun does so at once, instead of after the bolt or the pump, about a second later. Defaults to `1` (`0` in the original game).

Allied Assault only. It's for the game's own `global/mike_torso.st`; a pk3 with another is used as it is. A change counts from the next map or round on.

### `g_skipemptybolt`

If enabled, the Springfield and both KAR98s are reloaded right after their last round. Defaults to `1`. `0` is as in the original game, where the bolt is worked first, for one to two seconds.

Allied Assault only. It's for the game's own `global/mike_torso.st`; a pk3 with another is used as it is. A change counts from the next map or round on.

### `g_spectatefollow_firstperson`

How spectators view the player they follow, until they pick a view themselves:

- `0` (the default): from behind the player (third person)
- `1`: through the player's eyes, with their weapon, HUD and scope (first person)

Each spectator can switch with the `spectatemode` console command: `spectatemode 1` for first person, `spectatemode 0` for third person, or `spectatemode` alone to toggle. It can be bound to a key, for example `bind v spectatemode`. This works with original game clients too, as it only changes what the server sends.

MoHAA Reloaded clients have their own setting for this, Options > Gameplay > First-Person Spectating (`cg_spectatefirstperson`, switched with the Spectator View key, F by default). On any server they build the first-person view themselves from what the server sends a follower; on a server with `g_spectatefollow_firstperson 1` they ask for their setting with `spectatemode` instead, which shows the followed player's ammo too.

### `g_spectatefollow_stockbob`

Original game clients don't bob the view of a player they watch in first person, as they only know a player is walking from their own movement prediction. Set it to `1` to have the server add the view bob for them. It is worked out 20 times a second (`sv_fps`) instead of every frame, and the weapon moves with the view without swaying on its own. OpenMoHAA clients bob on their own and are left alone. Defaults to `0`.

### `g_teamdamage`

- `0` (the default): Friendly fire disabled.
- `1`: Friendly fire enabled.
- `2`: Reflective friendly fire (damage is applied only to the attacker, not teammates).
- `3`: Friendly fire with reflection (damage is applied to both the attacker and the teammate).

This variable is **bit-based**, so you can also combine values using `bitset`:
- `bitset g_teamdamage 0`: Enables friendly fire
- `bitset g_teamdamage 1`: Enables reflective friendly fire

### `g_teamkillkick`

Amount of team kills before the player is kicked off the server. Defaults to `5`.

### `g_teamkillwarn`

Amount of team kills before the player is warned. Defaults to `3`.

### `g_teamswitchdelay`

The minimum delay to wait before a player can switch teams again. Defaults to `15`, in Allied Assault to `20`.

### `rconpassword`

The password so players using the same password can execute commands remotely. By default, no password is set.

### `roundlimit`

Sets how long each round takes, in minutes. Defaults to `0`.

### `sv_dmspeedmult`

The speed multiplier in multiplayer. Defaults to `1.1`

### `sv_floodprotect`

Limits the amount of text a player can type.
- `0` (the default): There is no delay between commands
- `1`: Player will have to wait 1 second before typing a new command

### `sv_invulnerabletime`

Time in seconds at which a player is invulnerable after spawning. `0` means no invulnerability.
- Defaults to `0` (Allied Assault)
- Defaults to `3` (Spearhead and Breakthrough)

### `sv_gamespy`

- `0`: Disables gamespy, the server won't appear on the server browser
- `1` (the default): Enable GameSpy, the server will appear on the server browser

### `sv_hostname`

The name that appears on the server browser. Defaults to `Nameless OpenMoHAA Battle`.

### `sv_keywords`

Keywords, only relevant for server browsing software that handle this value. Not useful for the game client. By default, no keyword is set.

### `sv_maplist`

The map rotation, delimited by spaces. After the game ends, the server will start the next map in the rotation list. By default, the list is empty, which means the server restarts after the game ends.

### `sv_maxPing`

Maximum ping to allow clients to join with. `0` no maximum (the default).

### `sv_maxRate`

Maximum rate. `0` is unlimited (the default)

### `sv_minPing`

Minimum ping to allow clients to join with. `0` no minimum (the default).

### `sv_minRate`

Minimum rate at which clients receive data. `0` means no minimum (the default).

### `sv_privateClients`

The number of slots to reserve for players joining with the `password` set for when the server is full. The default is `0` (no reserved slot).

### `sv_privatePassword`

The password for players to use reserved slots. By default, no password is set.

### `sv_sprintmult`

The speed multiplier when the player is sprinting. The default is `1.2`.

### `sv_sprinton`

Whether or not to allow sprinting, which makes the player run faster after some time (defined by `sv_sprinttime_dm`)

- `0` (the default on Allied Assault): No sprint
- `1` (the default on Spearhead and Breakthrough): Enable sprinting

### `sv_sprinttime`

The time in seconds at which the player starts running faster. The default is `5`.

### `sv_team_spawn_interval`

Set the interval between spawns on team games.
- Defaults to `0` on Allied Assault
- Defaults to `15` on Spearhead and Breakthrough

### `timelimit`

This sets the elapsed time at which the game ends, in minutes. The winner being the player with the highest score at that time. Defaults to `0`.
