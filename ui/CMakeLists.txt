SET(SOURCES components/ui_comp_devicepanelitem.c
    components/ui_comp_lineedit.c
    components/ui_comp_sensorkv.c
    components/ui_comp.c
    screens/ui_LoginPage.c
    screens/ui_MainPage.c
    screens/ui_SettingPage.c
    screens/ui_DebugPage.c
    screens/ui_DetailPage.c
    screens/ui_AlbumPage.c
    ui_theme_manager.c
    ui_themes.c
    ui.c
    components/ui_comp_hook.c
    ui_helpers.c
    ui_events.c
    images/ui_img_place_holder_png.c
    ui_temporary_image.c
    fonts/ui_font_Sarasa.c
    fonts/ui_font_SarasaSmall.c)

add_library(ui ${SOURCES})
