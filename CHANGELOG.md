# Changelog

## 0.87.11 (2026-12-24)

- deps(release/0.87): Bump the release-0-87-patches group across 2 directories with 23 updates (#156)
- deps(release/0.87): Bump the release-0-87-patches group across 2 directories with 64 updates (#167)
- fix(networking): finish libsoup messages on the network thread (#194)
- deps(release/0.87): fix npm audit security advisories in dev lockfiles (#187)

## 0.87.10 (2026-12-02)

- [0.87] fix(network): complete fetch/XHR on Linux (from #160) (#165)

## 0.87.9 (2026-12-02)

- fix(text): measure room for Pango's trailing letter spacing (release/0.87) (#151)

## 0.87.8 (2026-12-01)

- Silence clang 20+ memcpy warnings in the Hermes build (#120)
- deps(release/0.87): Bump the release-0-87-patches group across 2 directories with 73 updates (#146)

## 0.87.7 (2026-11-02)

- Rulesets: release lines require the host self-tests; three self-test fixes (#103)
- Reanimated self-test: the decay step needs 3 positions on the way (#107)
- Fix CodeQL alerts; scan with advanced setup that skips Flow overrides (#108)

## 0.87.6 (2026-11-02)

- Support GTK 4.20+ fully (Yaru theming, dark variants, 26.04 self-tests and CI) (#95)
- Prebuilt hosts for Ubuntu 26.04 (#96)

## 0.87.5 (2026-10-20)

- CI: build the host and run every self-test on PRs (replaces the Phase 0 spike) (#84)

## 0.87.4 (2026-10-13)

- New README in the style of react-native-windows/macos, plan moved to docs/roadmap.md, npm keywords (#83)

## 0.87.3 (2026-10-13)

- Prebuilt hosts: fetch the Hermes headers even without autolinked libraries (#77)

## 0.87.2 (2026-10-13)

- Prebuilt hosts: hash only the linux/ files the package ships (#71)

## 0.87.1 (2026-10-13)

- Prebuilt hosts without a token, and for Debian 13, Fedora 44 and EL10 (#59)

## 0.87.0 (2026-10-11)

The first release: React Native 0.87.1 for Linux on GTK4, as an
out-of-tree platform like react-native-windows and react-native-macos.

### Core (Phase 1)

- A GTK4 host for React Native 0.87.1: Hermes, Fabric and TurboModules,
  React Native's C++ core built from source (ReactCxxPlatform, as React
  Native's Fantom tester).
- `<View>` and `<Text>` drawn with GSK and Pango: borders, radii, shadows,
  transforms, filters, gradients, nested text.
- Pressable, the Touchables, Button and hover from mouse and touch input;
  ScrollView with GTK's kinetic scrolling; FlatList and SectionList;
  Image (assets, http, files, data URIs); TextInput, Switch and
  ActivityIndicator as GTK's own controls.
- The `linux` platform for Metro (`Platform.OS === 'linux'`, `.linux.js`
  files) and Linux `Platform.constants`.
- The dev loop: Metro, reload, fast refresh, LogBox, React Native
  DevTools; `fetch`, `XMLHttpRequest` and `WebSocket` on libsoup.
- The CLI: `init-linux` and `run-linux`, with a shared build cache.

### Desktop (Phase 2)

- Dark mode (`Appearance`, `useColorScheme`) and libadwaita
  `PlatformColor`s.
- Text selection; keyboard focus, Tab order, focus rings, key events;
  `onMouseEnter`/`Leave`, `onAuxClick`, `tooltip`.
- Accessibility for Orca through AT-SPI, and `AccessibilityInfo`.
- Linking, AppState, Clipboard, font scaling, I18nManager RTL.

### Desktop parity (Phase 3)

- `<Modal>` in a window of its own; `Alert.alert` and `Alert.prompt`; file
  dialogs (`Dialogs`).
- Context menus and the app's menu bar; more windows (`Windows.open`);
  drag and drop with react-native-macos' props; desktop notifications.
- Window styles: windows without the desktop's title bar (`titleBar:
  'hidden'` or `'none'`, `AppOptions::titleBar`), `<TitleBar>` and
  `<WindowControls>` for one of the app's own, `windowDragRegion` on any
  View, and transparent windows.
- Native modules and components in C++: `init-linux-library`, and
  autolinking in `run-linux`.

### Packaging (Phase 4)

- `react-native package-linux`: the app's identity from app.json's `linux`
  block (id, name, summary, icon, categories, license, ...), a `.desktop`
  file, AppStream MetaInfo and hicolor icons. Formats: an installable tree
  (`dir`, with `install.sh`), Flatpak (a Flathub-style manifest that
  builds from source offline, and a bundle), `.deb` and `.rpm`.
- Packages ship a Release build of the host.
- Prebuilt hosts: the release attaches Debug and Release hosts for x86_64
  and aarch64 (Ubuntu 24.04 and derivatives), and `run-linux` and
  `package-linux` use them instead of building React Native and Hermes
  (`RNGTK_NO_PREBUILT=1` builds from source).
- Community library ports in `packages/`, autolinked: async-storage (JSON
  files under `$XDG_DATA_HOME/<app id>`), netinfo (GNetworkMonitor and
  NetworkManager), safe-area-context (`initialWindowMetrics`) and
  vector-icons (fonts through fontconfig).
- react-native-svg (librsvg) and react-native-webview (WebKitGTK 6.0)
  ports, with container components in the library API
  (`NativeComponent::insertChild`/`removeChild`).
- The app's command line takes `--initial-props JSON`.

### Gestures, animations and navigation (Phase 6)

- react-native-screens port (`@curiosity26/react-native-gtk4-screens`,
  libadwaita): native-stack on `AdwNavigationView` with `AdwHeaderBar`
  headers (header options, React views in the header, a search bar),
  slide transitions and back gestures, modals and form sheets as layers,
  `usePreventRemove`. Without the port, React Navigation's native-stack
  runs on react-native-screens' web components (the Metro config picks
  them on Linux).
- react-native-gesture-handler port (`@curiosity26/react-native-gtk4-gesture-handler`):
  `RNGestureHandlerModule` and `RNGestureHandlerDetector`, recognizers and
  orchestrator ported from the library's web implementation, on the host's
  pointer input (Tap, LongPress, Pan, Fling, Hover, Manual, Pinch and
  Rotation with touchpad pinches, Native), `RNGestureHandlerButton`
  (RectButton, Touchable and its feedback) and the library's ScrollView.
- react-native-worklets port (`@curiosity26/react-native-gtk4-worklets`):
  the library's shared C++ with its UI runtime on GTK's main thread;
  gesture-handler's bindings on it.
- react-native-reanimated 4 port (`@curiosity26/react-native-gtk4-reanimated`):
  the library's C++ engine and `ReanimatedModule` on worklets' UI runtime:
  shared values, animated styles and animations on the frame clock,
  animated scroll handlers and events, `measure`/`scrollTo`, frame
  callbacks, gesture-handler gestures driving animations with worklets,
  layout animations (entering, exiting, layout transitions), CSS
  animations and transitions; gesture-handler's `ReanimatedSwipeable` and
  `ReanimatedDrawerLayout`.
- Library API: `Package::setUp` gets an `rngtk::Host`: pointer observers
  (with touchpad pinches and scrolling), cancelling the JS responder's
  touches, views, components and event emitters by tag, `setNativeProps`
  (native Animated's path), scroll observers, device events,
  `runAfterMounts`; and for libraries that drive Fabric (Reanimated): the
  main and JS threads, the RuntimeScheduler, Fabric's Scheduler (commit
  hooks, event listeners), GdkFrameClock frames, props by tag, Hermes;
  services packages share (worklets' UI runtime).
- `BackHandler`: Alt+Left, the Back key and the mouse's back button send
  `hardwareBackPress`, as on react-native-windows; `exitApp()` quits.
- Fix: `setSize` on a window that's already shown resizes it on Wayland
  too (GDK only computed the new size on the compositor's next configure,
  which might not come).

### Releases (Phase 7)

- Versions follow React Native's major.minor: this package and every
  port are 0.87.x on React Native 0.87, each with its own patch, and the
  ports' peer range on this package is `0.87.x`. Older React Native
  lines are release branches (`release/0.83`) published under
  `v0.83-stable`.
- The release workflow, run by hand on `main` or a release line, gives
  each package that changed since its last release the next patch,
  commits the versions and changelogs, and publishes them. Pull requests
  don't change versions.
