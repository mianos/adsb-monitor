# Setting up your aircraft monitor

*The card that goes in the box. Written for the buyer, not for the operator — the
runbook is [setup.md](setup.md).*

This monitor shows the aircraft flying around you, live, on a radar screen. Each
shape is a real plane, in the air now, in the direction it is heading. Tap one to see
its callsign, height and speed.

It needs two things: power, and your Wi-Fi.

## If it came from someone else

It still remembers their Wi-Fi, and it only offers its own little setup network when
it has **no** network saved — so a monitor that has moved house will sit there
failing to join a network that is no longer in range. Clear the old one first:

1. Tap the **gear** at the bottom right of the screen.
2. Tap **Reset Wi-Fi**. It changes to **Tap again to reset Wi-Fi** — tap it again.
3. The screen says **Wi-Fi setup: join "adsb-setup"**. Carry on below.

*Sending it on? Do this before you unplug it and it arrives ready for the next
person.*

## 1. Power it up

Plug in the power supply and give it a moment. The screen lights up and says
**Connecting to Wi-Fi…**, then **Wi-Fi setup: join "adsb-setup"**. That is it telling
you it needs a network.

Use the supply that came with it. A laptop's USB port is not always enough — the
screen can flicker or the monitor can restart if it is starved of power.

## 2. Put it on your Wi-Fi

On your phone:

1. Open **Settings → Wi-Fi** and join the network called **adsb-setup**.
2. The setup page opens by itself. (If it doesn't, open a browser and go to
   `192.168.4.1`.)
3. Pick your home network from the list, type its password, and press **Save**.
4. Your phone will drop back to your normal network. That's expected.

The monitor restarts, joins your Wi-Fi, and starts showing aircraft. Allow a minute.
When it joins, the screen tells you the address of its settings page for a few
seconds: **http://adsb.local**, or an IP address if the name does not resolve on
your phone.

One thing that catches people out: the monitor uses the **2.4 GHz** band. If your
router offers one network name for both bands it will be fine. If it only offers
5 GHz, the monitor will not see it — turn on the 2.4 GHz network, or give it its own
name, and try again.

## 3. Tell it where you are

On the settings page, put your latitude and longitude in the two boxes and save.
That does two things: it centres the radar on you, and it fetches the coastline for
that spot, which takes about a minute. If you are not sure of the numbers, any map
app will give them to you — south and west are negative.

The settings page is at **http://adsb.local** from a phone or laptop on the same
network, or at the IP address the screen showed. The gear menu keeps both under
**Web page**, so you can always find it again.

## 4. The little symbols

The amber symbols are landmarks — an airport, a bridge, an opera house, a block of
towers. They are set for Sydney: if you are somewhere else they simply stay off the
screen, and you can remove them or put your own in their place.

On the settings page, under **Landmarks**, remove a row with **Remove** and press
**Save landmarks**. To add one, drop an SVG or PNG into that box and drag it to the
right spot on the little map; the map is the same coastline and range rings the
screen draws, so the harbour is where the harbour is. They are 24 pixels, so keep
the drawing simple — a silhouette reads, fine detail does not.

## 5. That's it

The screen fills with the aircraft near you. The line above the gear tells you how
many are in the air and how many seconds ago it last checked.

- **The rings** are distance from you: 5, 10, 25 and 50 nautical miles.
- **The green line** is the coast around you. It is made for the latitude and
  longitude on the settings page, so it follows the monitor when you move it.
- **Tap an aircraft** for its callsign, altitude and speed. Tap empty space to clear.
- **The + and −** step the range in and out.

The gear in the corner opens the settings: **Brightness** with − and +, **Sweep** for
the rotating radar line, **Metric** for metres and km/h instead of feet and knots,
**Coast** to turn the coastline off, and **Done**.

If the screen is too bright at night, that is the brightness control — it goes a long
way down.

## If something isn't right

| What you see | What it means |
|---|---|
| Screen completely dark | Tap where the gear sits and press **+** a few times. If it is still dark, the power supply is too weak — use the one in the box. |
| **No Wi-Fi set up** | It has no network saved. Join **adsb-setup** from your phone, as in step 2. |
| **Can't join Wi-Fi: network not found** | The network it remembers is not there any more — a new router, or a new house. Tap the gear, then **Reset Wi-Fi** twice, and set it up again. |
| **Can't join Wi-Fi: wrong password** | Same: **Reset Wi-Fi** twice and re-enter it. |
| **Wi-Fi setup: join "adsb-setup"** | It is waiting for you. Join that network and the page opens. |
| **Fetching** and nothing appears | It is on your Wi-Fi but cannot reach the aircraft data. Check the internet is working; it can take a minute after a restart. |
| **0 in the air** | Nobody is flying within 50 nm, which happens at quiet times. If it stays at 0 for hours, the location may be wrong — see below. |
| The coastline is somewhere else | Check the latitude and longitude on the settings page. The monitor fetches a coastline for whatever is in those two boxes, so a typo puts the coast in the wrong place. |

## Two small things worth knowing

It uses about 10 MB of internet an hour, continuously. If your connection is metered,
that is worth knowing before you leave it running for a month.

If you move house, change the latitude and longitude on the settings page and the
monitor fetches the coastline for the new place by itself. It takes a minute the
first time — the coast is being cut to order at the other end — and the old map
stays on screen until the new one is ready. If it cannot reach the map service it
keeps the old one and tries again at the next restart; nothing else changes. The
landmarks stay where they were put, so you will want to replace them too.

---

*Coastline data © OpenStreetMap contributors, available under the Open Database
Licence. Landmark symbols from [game-icons.net](https://game-icons.net), CC BY 3.0.*
