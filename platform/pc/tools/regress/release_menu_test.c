/* Exercise the actual screen compositor and menu model with a Vita-format surface. */
#include "pc_gpu_window.c"
#include "pc_overlay.c"
#include <assert.h>

int g_pcProfileSetting, g_camInvertX, g_camInvertY, g_btnLabels, g_vitaGpuSchedule;
int gTacticalMode;
int PC_AtTitleMenu(void) { return 1; }
void PC_SyncBalance(void) {}
const char *PC_LangBootFolder(void) { return NULL; }
int PC_SaveArchiveListAlloc(PC_SaveArchive **out) { *out = NULL; return 0; }
void PC_SaveArchiveListFree(PC_SaveArchive *out) { (void)out; }
int PC_GetDeployDir(char *out, size_t size) { (void)out; (void)size; return 0; }
int PC_SaveIniConfig(const char *section, const char *key, const char *value) {
    (void)section;
    (void)key;
    (void)value;
    return 1;
}

static int failSave;
int PC_ReleaseSaveBatch(const char *const *keys, const char *const *values, int count) {
    (void)keys;
    (void)values;
    (void)count;
    return !failSave;
}

enum { W = 960, H = 544, PITCH = W * 4 + 8 };
static unsigned char surface[H * PITCH];

static void CheckGlyphs(const char *text) {
    for (; *text; text++) {
        unsigned char rows[7];
        assert(glyphRows(*text, rows));
    }
}

static void CheckCurrentScreen(void) {
    char line[55];
    const char *help = PC_ReleaseMenuHelp();
    for (int i = 0; i < 2; i++) {
        help = releaseWrapLine(help, line, sizeof(line));
        CheckGlyphs(line);
        assert(ovlTextPx(line, 2) <= 646);
    }
    assert(!*help);

    const char *title = PC_ReleaseMenuTitle();
    CheckGlyphs(title);
    assert(ovlTextPx(title, 3) <= 646);
    for (int i = 0; i < PC_ReleaseMenuCount(); ++i) {
        const char *value;
        const char *label = PC_ReleaseMenuRow(i, &value);
        CheckGlyphs(label);
        if (value) {
            CheckGlyphs(value);
            assert(ovlTextPx(label, 2) + ovlTextPx(value, 2) + 22 <= 636);
        }
    }
    const char *status = PC_ReleaseMenuStatus(), *power = PC_ReleaseMenuClockLine();
    CheckGlyphs(status);
    CheckGlyphs(power);
    assert(ovlTextPx(status, 2) <= 646 && ovlTextPx(power, 2) <= 646);

    memset(surface, 0x5a, sizeof(surface));
    s_rgbaScratch = surface;
    s_texturePitch = PITCH;
    drawReleaseSettings(W, H);
    assert(surface[50 * PITCH + 132 * 4] != 0x5a);
    for (int y = 0; y < H; ++y)
        for (int x = W * 4; x < PITCH; ++x) assert(surface[y * PITCH + x] == 0x5a);
}

int main(void) {
    for (int c = ' '; c <= '~'; c++) {
        unsigned char rows[7];
        assert(glyphRows(c, rows));
        for (int y = 0; y < 7; y++) assert(rows[y] < 32);
        if (c >= 'a' && c <= 'z') {
            unsigned char upper[7], unknown[7];
            assert(glyphRows(c - 'a' + 'A', upper));
            assert(!glyphRows(0, unknown));
            assert(memcmp(rows, unknown, sizeof(rows)) && memcmp(rows, upper, sizeof(rows)));
        }
    }
    PC_ReleaseSettingBoot();
    CheckCurrentScreen();
    MovieStatus();
    for (group = 0; group < VH_SETTING_GROUPS; ++group) {
        for (selected = 0; selected < PC_ReleaseMenuCount(); ++selected) {
            int row = SettingAt(selected);
            CheckCurrentScreen();
            if (row < 0) continue;
            const PcReleaseSetting *setting = &pcReleaseSettings[row];
            int first = setting->choices ? 0 : 1;
            /* Check every value. Only the first/last numeric values need a screen redraw. */
            for (edit = first; edit <= setting->maximum; ++edit) {
                const char *value;
                PC_ReleaseMenuRow(selected, &value);
                CheckGlyphs(value);
                assert(ovlTextPx(value, 2) < 300);
                if (setting->choices || edit == first || edit == setting->maximum)
                    CheckCurrentScreen();
            }
            edit = -1;
            if (setting->restart && setting->maximum) {
                int alternate = setting->defaults == first ? first + 1 : first;
                assert(PC_ReleaseSettingWrite(row, alternate));
                CheckCurrentScreen();                  /* restart marker */
                assert(PC_ReleaseSettingWrite(row, setting->defaults));
            }
        }
    }
    group = VH_GRAPHICS;
    selected = 0;
    SettingsInput(OVL_BTN_RIGHT);
    CheckCurrentScreen();
    failSave = 1;
    SettingsInput(OVL_BTN_CIRCLE);
    CheckCurrentScreen();
    failSave = 0;
    SettingsInput(OVL_BTN_RIGHT);
    SettingsInput(OVL_BTN_CIRCLE);
    CheckCurrentScreen();
    group = -1;
    selected = VH_SETTING_GROUPS + 1;
    SettingsInput(OVL_BTN_CIRCLE);
    CheckCurrentScreen();
    failSave = 1;
    SettingsInput(OVL_BTN_CIRCLE);
    CheckCurrentScreen();
    failSave = 0;
    SettingsInput(OVL_BTN_CIRCLE);
    SettingsInput(OVL_BTN_CIRCLE);
    CheckCurrentScreen();
    puts("Printable ASCII, live menu strings, reset prompts, wrapping and 960x544 RGBA layout PASS");
}
