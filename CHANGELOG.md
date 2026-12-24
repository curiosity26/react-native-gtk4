# Changelog

## 0.83.10 (2026-12-24)

- deps(release/0.83): Bump the release-0-83-patches group across 2 directories with 22 updates (#153)
- deps(release/0.83): Bump the release-0-83-patches group across 2 directories with 70 updates (#170)
- fix(networking): finish libsoup messages on the network thread (#190)
- deps(release/0.83): fix npm audit security advisories in dev lockfiles (#183)

## 0.83.9 (2026-12-02)

- fix(network): complete fetch/XHR on Linux: cookies, Blob, response URL, headers, text decoding (#160)

## 0.83.8 (2026-12-01)

- fix(text): measure room for Pango's trailing letter spacing (#147)

## 0.83.7 (2026-12-01)

- [0.83] Silence clang 20+ memcpy warnings in the Hermes build (#122)
- deps(release/0.83): Bump the release-0-83-patches group across 2 directories with 2 updates (#130)
- deps(release/0.83): Bump the release-0-83-patches group across 2 directories with 22 updates (#134)
- deps(release/0.83): Bump the release-0-83-patches group across 2 directories with 37 updates (#142)

## 0.83.6 (2026-11-02)

- deps(release/0.83): Bump the release-0-83-patches group across 2 directories with 37 updates (#111)
- [0.83] Remove the spike CI job (#112)
- [0.83] Fix CodeQL alerts; scan with advanced setup that skips Flow overrides (from #108) (#117)

## 0.83.5 (2026-11-02)

- [0.83] Support GTK 4.20+ and Ubuntu 26.04 prebuilts (from #95, #96) (#98)
- [0.83] CI: host self-tests on Ubuntu 24.04 and 26.04 (#102)

## 0.83.4 (2026-10-13)

- [0.83] Prebuilt hosts: fetch the Hermes headers even without autolinked libraries (#78)

## 0.83.3 (2026-10-13)

- [0.83] Prebuilt hosts: hash only the linux/ files the package ships (#72)

## 0.83.2 (2026-10-13)

- Prebuilt hosts without a token, and for Debian 13, Fedora 44/45 and EL10 (0.83) (#60)
- Hosts build on Fedora 44/45 and EL10 with React Native 0.83 and 0.84 (#64)

## 0.83.1 (2026-10-11)

- Fix: `setSize` on a window that's already shown resizes it on Wayland
  too (GDK only computed the new size on the compositor's next configure,
  which might not come).

## 0.83.0 (2026-10-11)

The first release: React Native 0.83.10 for Linux on GTK4, as an
out-of-tree platform like react-native-windows and react-native-macos.

### Core (Phase 1)

- A GTK4 host for React Native 0.83.10: Hermes, Fabric and TurboModules,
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
