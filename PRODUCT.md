# Product

<!-- impeccable:product-schema 1 -->

## Platform

web

The in-scope surfaces are wider than this schema value can say. Design work covers three kinds of surface:

- **Web pages:** plugin pages, web dashboards and the docs site. These are the only surfaces Impeccable's browser tools can open.
- **The WinUI 3 settings app:** a native Windows app, reviewed by reading its XAML and code.
- **What appears in-game and in VR:** kneeboard pages as the pilot sees them in the headset or overlay.

## Users

The primary users are **flight-sim pilots flying in VR**, mainly in DCS World. They read reference material and take notes in the headset, in the middle of a flight.

They can't use a mouse in-game. They work the kneeboard with joystick or HOTAS bindings, with a graphics tablet such as a Wacom or Huion, or with remote controls such as a Stream Deck or VoiceAttack. Phones and iPad-style tablets are not supported.

Other audiences are not ruled out (flat-screen pilots, sim racers, plugin authors), but they are not where design decisions start.

## Product Purpose

OpenKneeboard shows reference information and takes notes in games, especially flight simulators, including in VR. Content includes:

- PDFs, images and text files
- an endless notebook
- DCS mission briefings and data
- captured windows
- web dashboards
- plugin apps

Success means a pilot can find and read what they need, or write it down, without leaving the cockpit or the headset.

## Positioning

This repository is a fork of OpenKneeboard that is being ported to Rust. Over time it will diverge from upstream and become its own product, in features and in identity.

The first new capability unique to the fork is the v2 plugin platform. Sandboxed WebAssembly back ends get only the permissions the user approves, and pair with web pages shown as kneeboard apps.

## Operating Context

- **In the sim:** the pilot is usually in a VR headset in DCS. The kneeboard is a panel in view, often small, read at a glance under time pressure. Hands are on HOTAS or a tablet pen.
- **Outside the sim:** the pilot configures apps, kneeboards, profiles, bindings and plugins in the WinUI app on the desktop, with a mouse.
- **Plugins:** plugin pages run in an embedded Chromium browser. During a mission, plugin back ends receive DCS data (aircraft, position, fuel, route, messages).

## Capabilities and Constraints

Confirmed capabilities include:

- apps, profiles and bookmarks
- several kneeboards, each with its own apps and place in VR
- VR zoom
- tint and brightness controls
- window capture
- graphics-tablet input
- DCS integration
- web dashboards with a JavaScript API (`data/OpenKneeboard*.d.ts`)
- v2 plugins with an approval-based permission model

App-wide units are set under Settings > Units (distance, altitude, speed, fuel). Plugins and dashboards follow that setting unless a plugin has its own override.

Constraints:

- **Input:** no mouse in-game. Every in-game interaction must work with button bindings or a tablet pen.
- **Rendering:** OpenKneeboard hooks the game's rendering and input pipelines, so it carries an anti-cheat caveat that it states openly.
- **Toolchain:** the WinUI app requires Windows and the Visual Studio (MSVC) toolchain.

Open decisions:

- whether the fork keeps the OpenKneeboard name, logo and voice (see Brand Commitments);
- the fork's own product scope beyond the Rust port and v2 plugins.

## Brand Commitments

Not decided: whether the fork keeps the upstream OpenKneeboard name, assets and plain-spoken docs voice, or changes them. Until that is decided, treat the existing name and assets as the incumbent identity. Don't build on them as binding, and don't replace them.

## Evidence on Hand

- Screenshots in `docs/screenshots/`: the main app, non-VR, VR theater, iRacing dashboards, bookmarks, the endless notebook, graphics-tablet setup and DCS mission views.
- Feature docs in `docs/features/` and how-to guides in `docs/how-to/`.
- Plugin author docs in `docs/api/web-dashboards/` (v1 and v2), and the internals in `docs/internals/`.
- Three sample plugins, built from the code in `plugins/`: moving map, fuel ladder and flight log.

There are no testimonials, usage metrics or press items in the repository. Don't invent any.

## Product Principles

1. **Readable in the headset first.** A surface that works on a desktop monitor but not at kneeboard size in VR has failed.
2. **Usable without a mouse.** In-game actions map to buttons or a pen.
3. **Stay out of the flight.** Glanceable, quiet and predictable. The pilot's attention belongs to flying.
4. **Users grant power explicitly.** Plugins get only what the user approves, and the app says plainly what each permission allows.

## Accessibility & Inclusion

- Legibility at small sizes and at VR resolution is a core need.
- The app already offers tint and brightness controls for night flying and different headsets.
- Every in-game interaction has to work without a mouse.

No formal standard (such as WCAG level) has been set.
