SET(SOURCES components/ui_comp_lineedit.c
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
    ui_temporary_image.c
    fonts/ui_font_Maple.c)

add_library(ui ${SOURCES})
