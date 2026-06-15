SET(SOURCES components/ui_comp_mqttconfig.c
    components/ui_comp_quickcontroler.c
    components/ui_comp_singledevicepanel.c
    components/ui_comp.c
    screens/ui_LoginPage.c
    screens/ui_MainPage.c
    screens/ui_SettingPage.c
    screens/ui_DebugPage.c
    screens/ui_DetailPage.c
    ui_theme_manager.c
    ui_themes.c
    ui.c
    components/ui_comp_hook.c
    ui_helpers.c
    ui_events.c
    images/ui_img_430608910.c
    images/ui_img_1232414939.c
    images/ui_img_1554221632.c
    images/ui_img_873229290.c
    images/ui_img_523486646.c
    images/ui_img_1424953391.c
    images/ui_img_co2_png.c
    images/ui_img_700230362.c
    ui_temporary_image.c
    fonts/ui_font_zhunyuan.c)

add_library(ui ${SOURCES})
