# Greeter selection and authentication

The login panel uses the effective pre-session palette. Account changes never
look up personal appearance files. The polygon, wallpaper, avatar artwork and
native response field keep their existing geometry. The panel uses an elevated
surface and passive boundaries. Log in uses the styled primary action.

All selectors keep HnIconComboBox popup sizing. The account HnListDelegate
commits currentIndex and uses its contentForeground for the name. Keyboard
input marks highlightedIndex independently. Escape belongs to the open popup
before either window shortcut. Layout activation still reads the compositor
choice back after the request, including on failure.

Controller.statusKind shares the status notification. The origin classifies
each transition. Ready and progress use secondary text, prompts and cancellation
remain informational, missing input warns, failures use error and successful
authentication or simulated actions use success. A fresh attempt clears stale
failures. Caps Lock and configuration messages keep explicit labels. The
authentication transport and sanitization are unchanged.

## Local evidence

Isolated controller tests and production QML with fake services passed under
Holonight and Fusion, including popup navigation, cancellation, overflow,
layout rollback, masking, reveal, OTP, fingerprint, retries and power actions.
Windowed demo startup used synthetic accounts, isolated homes and inaccessible
service buses for all four scenarios under both styles.

The offscreen matrix covered 16 schemes and four scale and corner combinations
per axis on Dark, Light, Mocha and Latte. An open account popup retained its
choice and distinct keyboard candidate across five accents per scheme.
The selected name and primary action matched onPrimary throughout. The lowest
of 240 normal, hover and pressed contrast ratios was 4.5001:1.

Native compositor focus and fractional clipping still need manual review.
Track the transformed native caret separately in
[UQC-217](../unified-qtquick-controls/UQC-217.md). No live installation was used.
