---
parent: Features
---

# Multiple Kneeboards

OpenKneeboard supports several kneeboards in VR. In a flight simulator, you might want one on each knee; in a racing sim, one for each overlay.

Each kneeboard has its own apps, position and size. An app can be on more than one kneeboard, and it has the same content everywhere: if you draw on a page on one kneeboard, the drawing is on that page on every kneeboard.

The Kneeboards page shows them all:

![The Kneeboards page with two kneeboards](../screenshots/kneeboards.png)

## Adding a kneeboard

1. Open Kneeboards -> Add kneeboard, and give it a name if you like
2. Click "Edit layout"
3. Drag it into place, or use the numbers below the drawing for its position and size

![The layout page](../screenshots/kneeboard-layout.png)

The drawing is a guide: your cockpit can be different. Check the position in the headset, and recenter first.

To rename a kneeboard, click "Rename" next to its name on this page, on the Assign apps page, or on its own page.

## Choosing the apps

Open Kneeboards -> Assign apps, then drag each app to a kneeboard, or select an app and use the buttons. "Clear all" takes every app off one kneeboard; the apps and their settings stay, and "Undo" brings them back. If "Cycle through all apps" is on, the kneeboard still shows every app: turn that off first to empty it.

![The Assign apps page](../screenshots/assign-apps.png)

You can also do this for one kneeboard on its own page, or for one app on the app's page.

"Previous app" and "Next app" go through the apps of the kneeboard in the order shown on its page. If "Cycle through all apps" is on for that kneeboard, every other app comes after them.

## Showing an app in the game

The OpenKneeboard window has its own view: clicking an app or turning a page there doesn't change what you see in the game. To put an app and its current page on a kneeboard, click "Show on" on the app's page, or "Show now" on the kneeboard's page. Both pages say which app is showing now.

## Hiding or deleting a kneeboard

Open the kneeboard's page from Kneeboards.

- To hide it, turn off "Show in VR"; it keeps its apps and position
- To remove it, click "Delete"

## Switching between kneeboards

In VR, looking at a kneeboard makes it the active one: graphics tablets and bindings then affect that kneeboard. You can see if this is working because the in-game toolbar moves to the active kneeboard.

To always use the first kneeboard instead, turn off "Change the active kneeboard by looking" in Settings -> Virtual Reality. You can change how close you need to look with "Look area" on the kneeboard's page.

You can also bind a button or combination to swap the first two kneeboards in Settings -> Input, or use the [remote controls](../features/remote-controls.md), e.g. from Voice Attack or a StreamDeck. This also works without VR: [OpenKneeboard-Viewer](../how-to/OpenKneeboard-Viewer.md) shows the first kneeboard, so swapping shows the other one. You can also press `2` in the Viewer.
