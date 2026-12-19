int main(void) {
    // Load the legacy record through the new firmware before the first v2 write.
    const uint8_t legacy[9] = {80,15,120,6,0,1,0,0,0};
    memcpy(blob, legacy, sizeof(blob));
    present = true;
    lp_settings_rate(42);
    assert(lp_settings_init());
    assert(lp_settings_get().brightness == 80 && lp_settings_get().status_light);
    assert(!lp_settings_write(lightSave, sizeof(lightSave)));
    assert(lp_settings_write_extension(lightSave, sizeof(lightSave)));
    assert(!lp_settings_write_extension(lightSave, sizeof(lightSave)));
    uint8_t latest[42];
    assert(lp_settings_read_extension(latest) && !memcmp(latest, lightRead, sizeof(latest)));
    state.status_light = true;
    assert(lp_settings_init() && !lp_settings_get().status_light);
    uint8_t old_read[40];
    assert(lp_settings_read(old_read) && old_read[0] == 1 && old_read[3] == 2);
    uint8_t old_save[12] = {1,3,0,2,0,0,0,60,15,120,6,0};
    assert(lp_settings_write(old_save, sizeof(old_save)) && !lp_settings_get().status_light);
    lightSave[3] = 3;
    lightSave[12] = 1;
    failed = true;
    assert(!lp_settings_write_extension(lightSave, sizeof(lightSave)));
    assert(!lp_settings_get().status_light && lp_settings_get().revision == 3);
    failed = false;
    busy = true;
    assert(!lp_settings_write_extension(lightSave, sizeof(lightSave)));
    assert(lp_settings_read_extension(latest) && latest[40] == 0 && latest[41] == 0);
    busy = false;
    assert(lp_settings_write_extension(lightSave, sizeof(lightSave)));
    assert(lp_settings_get().status_light);
    assert(lp_settings_command(3));
    assert(lp_settings_init() && !present && !extended_present);
}
