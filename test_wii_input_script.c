/* Tests the launcher's scripted button presses (wii_input_script.c): grammar, refusals, and which
 * WPAD_BUTTON_* bits are held at each retrace. Compares against the rules written in wii_input_script.h only. */
#include "wii_input_script.h"
#include "wii_wpad.h"
#include <stdio.h>
#include <string.h>

static int checks, failed;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static int refused(const char* s, const char* expect)
{
    char err[160];
    const int r = wii_input_script_parse(s, err, sizeof err);
    if (r != -1 || wii_input_script_count() != 0 || !strstr(err, expect)) {
        printf("  script \"%s\": r=%d err=\"%s\" (expected \"%s\")\n", s, r, err, expect);
        return 0;
    }
    return 1;
}

int main(void)
{
    char err[160];

    /* single press, default hold 6 */
    CHECK(wii_input_script_parse("A@600", err, sizeof err) == 1);
    CHECK(wii_input_script_buttons(599) == 0);
    CHECK(wii_input_script_buttons(600) == WPAD_BUTTON_A);
    CHECK(wii_input_script_buttons(605) == WPAD_BUTTON_A);
    CHECK(wii_input_script_buttons(606) == 0);
    CHECK(wii_input_script_buttons(100000) == 0);

    /* combined buttons, case-insensitive, explicit hold */
    CHECK(wii_input_script_parse("a+2+Plus@10:3", err, sizeof err) == 1);
    CHECK(wii_input_script_buttons(10) == (WPAD_BUTTON_A | WPAD_BUTTON_2 | WPAD_BUTTON_PLUS));
    CHECK(wii_input_script_buttons(12) == (WPAD_BUTTON_A | WPAD_BUTTON_2 | WPAD_BUTTON_PLUS));
    CHECK(wii_input_script_buttons(13) == 0);

    /* every name maps to its WPAD bit; all together = the core mask KPADReadEx keeps */
    CHECK(wii_input_script_parse("A+B+1+2+PLUS+MINUS+HOME+UP+DOWN+LEFT+RIGHT@0", err, sizeof err) == 1);
    CHECK(wii_input_script_buttons(0) == WPAD_CORE_BUTTON_MASK);
    CHECK(wii_input_script_parse("1@0", err, sizeof err) == 1 && wii_input_script_buttons(0) == WPAD_BUTTON_1);
    CHECK(wii_input_script_parse("left@0", err, sizeof err) == 1 && wii_input_script_buttons(0) == WPAD_BUTTON_LEFT);

    /* repeat: presses at 100, 160, 220 (END 250 is not a press start), each 6 frames */
    CHECK(wii_input_script_parse("2@100-250/60", err, sizeof err) == 1);
    CHECK(wii_input_script_buttons(99) == 0);
    CHECK(wii_input_script_buttons(100) == WPAD_BUTTON_2 && wii_input_script_buttons(105) == WPAD_BUTTON_2);
    CHECK(wii_input_script_buttons(106) == 0 && wii_input_script_buttons(159) == 0);   /* released between presses */
    CHECK(wii_input_script_buttons(160) == WPAD_BUTTON_2);
    CHECK(wii_input_script_buttons(220) == WPAD_BUTTON_2 && wii_input_script_buttons(225) == WPAD_BUTTON_2);
    CHECK(wii_input_script_buttons(226) == 0);
    CHECK(wii_input_script_buttons(280) == 0);                                         /* 280 > END: no press */
    CHECK(wii_input_script_buttons(100000) == 0);

    /* END exactly on a press start: that press happens and runs its full hold past END */
    CHECK(wii_input_script_parse("B@0-20/10:2", err, sizeof err) == 1);
    CHECK(wii_input_script_buttons(20) == WPAD_BUTTON_B && wii_input_script_buttons(21) == WPAD_BUTTON_B);
    CHECK(wii_input_script_buttons(22) == 0 && wii_input_script_buttons(30) == 0);

    /* several entries: overlapping buttons are OR'ed */
    CHECK(wii_input_script_parse("A@10:10,B@15,HOME@500", err, sizeof err) == 3);
    CHECK(wii_input_script_buttons(12) == WPAD_BUTTON_A);
    CHECK(wii_input_script_buttons(16) == (WPAD_BUTTON_A | WPAD_BUTTON_B));
    CHECK(wii_input_script_buttons(20) == WPAD_BUTTON_B);
    CHECK(wii_input_script_buttons(21) == 0);
    CHECK(wii_input_script_buttons(500) == WPAD_BUTTON_HOME);

    /* SHAKE: its own bit, outside what KPAD reports as buttons */
    CHECK(wii_input_script_parse("SHAKE+RIGHT@40", err, sizeof err) == 1);
    CHECK(wii_input_script_buttons(40) == (WII_INPUT_SHAKE | WPAD_BUTTON_RIGHT) && !(WII_INPUT_SHAKE & WPAD_CORE_BUTTON_MASK));

    /* live buttons: ignored until enabled; the first press replaces the script for good; a tap between two takes is
       reported once; a held button is reported every time; set / release / press again between takes = still held */
    {
        int live = -1;
        CHECK(wii_input_script_parse("A@100-900/100", err, sizeof err) == 1);
        wii_input_live_set(WPAD_BUTTON_B); wii_input_live_set(0);
        CHECK(!wii_input_live_active() && wii_input_buttons(100, &live) == WPAD_BUTTON_A && live == 0);
        wii_input_live_enable(1);
        wii_input_live_set(0);
        CHECK(!wii_input_live_active() && wii_input_buttons(200, &live) == WPAD_BUTTON_A && live == 0);
        wii_input_live_set(WPAD_BUTTON_2); wii_input_live_set(0);
        CHECK(wii_input_live_active());
        CHECK(wii_input_buttons(300, &live) == WPAD_BUTTON_2 && live == 1);      /* the script's A is gone */
        CHECK(wii_input_buttons(301, &live) == 0);
        wii_input_live_set(WPAD_BUTTON_DOWN | WPAD_BUTTON_1);
        CHECK(wii_input_buttons(302, NULL) == (WPAD_BUTTON_DOWN | WPAD_BUTTON_1) && wii_input_buttons(303, NULL) == (WPAD_BUTTON_DOWN | WPAD_BUTTON_1));
        wii_input_live_set(WPAD_BUTTON_DOWN | WII_INPUT_SHAKE); wii_input_live_set(WPAD_BUTTON_DOWN);
        CHECK(wii_input_buttons(304, NULL) == (WPAD_BUTTON_DOWN | WII_INPUT_SHAKE) && wii_input_buttons(305, NULL) == WPAD_BUTTON_DOWN);
        wii_input_live_set(0);
        CHECK(wii_input_buttons(400, &live) == 0 && live == 1);
    }

    /* refusals leave the script empty (a bad script never half-runs) */
    CHECK(refused("", "empty script"));
    CHECK(refused("A600", "missing '@'"));
    CHECK(refused("Z@600", "unknown button"));
    CHECK(refused("A+@600", "empty button name"));
    CHECK(refused("@600", "no button"));
    CHECK(refused("A@", "missing start frame"));
    CHECK(refused("A@600-900", "START-END/EVERY"));
    CHECK(refused("A@600-900/0", "EVERY must be"));
    CHECK(refused("A@900-600/60", "END before START"));
    CHECK(refused("A@600:0", "HOLD must be a number"));
    CHECK(refused("A@600-900/6", "HOLD must be shorter"));
    CHECK(refused("A@600x", "unexpected text"));
    CHECK(refused("A@600,", "empty entry"));
    CHECK(refused("A@600,,B@1", "empty entry"));
    CHECK(refused("A@99999999999999999999999", "missing start frame"));    /* overflow refused, not wrapped */
    CHECK(wii_input_script_parse("A@1", err, sizeof err) == 1);
    CHECK(refused("A@1,Q@2", "unknown button"));                         /* earlier good entry dropped too */
    CHECK(wii_input_script_buttons(1) == 0);
    {
        char big[WII_INPUT_SCRIPT_MAX * 8 + 16] = "";
        for (int i = 0; i <= WII_INPUT_SCRIPT_MAX; i++) strcat(big, i ? ",A@1" : "A@1");
        CHECK(refused(big, "too many entries"));
    }
    /* another frame 0: nothing before it, everything shifted; the next script starts at 0 again */
    CHECK(wii_input_script_parse("A@10:5,B@20-40/10:3", err, sizeof err) == 2);
    { uint32_t was[100]; int same = 1;
      for (int i = 0; i < 100; i++) was[i] = wii_input_script_buttons((uint64_t)i);
      wii_input_script_origin(1000);
      for (int i = 0; i < 1000; i++) same &= wii_input_script_buttons((uint64_t)i) == 0;
      for (int i = 0; i < 100; i++) same &= wii_input_script_buttons(1000 + (uint64_t)i) == was[i];
      CHECK(same && was[10] && was[20] && was[42] && !was[43]); }
    CHECK(wii_input_script_parse("A@1", err, sizeof err) == 1 && wii_input_script_buttons(1) != 0);
    /* tilt: from the script until a sensor has said something */
    CHECK(wii_input_script_parse("TILTR@10:5,tiltl+2@20:5", err, sizeof err) == 2);
    CHECK(wii_input_script_buttons(12) == WII_INPUT_TILT_R && wii_input_script_buttons(22) == (WII_INPUT_TILT_L | WPAD_BUTTON_2));
    CHECK(!((WII_INPUT_TILT_R | WII_INPUT_TILT_L | WII_INPUT_SHAKE) & WPAD_CORE_BUTTON_MASK) && !(WII_INPUT_SHAKE & (WII_INPUT_TILT_R | WII_INPUT_TILT_L)));
    CHECK(wii_input_tilt(0) == 0 && wii_input_tilt(WII_INPUT_TILT_R) == 0.5f && wii_input_tilt(WII_INPUT_TILT_L) == -0.5f);
    wii_input_tilt_set(0); CHECK(wii_input_tilt(WII_INPUT_TILT_R) == 0);
    wii_input_tilt_set(-0.25f); CHECK(wii_input_tilt(0) == -0.25f);
    wii_input_tilt_set(3); CHECK(wii_input_tilt(0) == 1); wii_input_tilt_set(-3); CHECK(wii_input_tilt(0) == -1);
    wii_input_script_clear();
    CHECK(wii_input_script_count() == 0 && wii_input_script_buttons(1) == 0);

    printf("wii_input_script: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
