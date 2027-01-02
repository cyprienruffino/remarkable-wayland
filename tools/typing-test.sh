#!/bin/sh
# Types in Firefox's address bar, on a PC, and adds up what was refreshed:
#   tools/typing-test.sh result/bin/remarkable-wayland-appload
# While typing, nothing large should be refreshed in UI mode (it would flash);
# once it stops, one large UI refresh. Needs Firefox, and reNix-devtools'
# qtfb-run and qtfb-summary. Takes about 25 s.
set -e
[ $# -eq 1 ] || { sed -n '3s/^#  *//p' "$0" >&2; exit 1; }
profile=$(mktemp -d)
trap 'rm -rf "$profile"' EXIT
cat > "$profile/user.js" <<PREFS
user_pref("browser.aboutwelcome.enabled", false);
user_pref("browser.newtabpage.enabled", false);
user_pref("browser.shell.checkDefaultBrowser", false);
user_pref("browser.startup.homepage", "about:blank");
user_pref("browser.startup.homepage_override.mstone", "ignore");
user_pref("datareporting.policy.dataSubmissionEnabled", false);
user_pref("termsofuse.bypassNotification", true);
user_pref("trailhead.firstrun.didSeeAboutWelcome", true);
PREFS
qtfb-run "$1" -s 2 -- firefox --no-remote --profile "$profile" 2> "$profile/log" << 'COMMANDS' | qtfb-summary
wait 8
touch 760 120
wait 2
mark idle
wait 3
mark typing slowly
type 0.9 hello
mark stopped
wait 4
mark typing fast
type 0.35 world
mark stopped
wait 4
mark closing
quit
COMMANDS
