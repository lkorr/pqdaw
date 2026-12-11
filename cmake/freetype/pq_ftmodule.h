/* SZ.1: the FreeType modules pqdaw registers (replaces freetype/config/ftmodule.h via FT_CONFIG_MODULES_H).
 * pqdaw only loads its bundled TrueType (glyf) fonts, assets/fonts/Inter-*.ttf, and renders them anti-aliased:
 * the TrueType driver + SFNT tables, the auto-hinter (FT_LOAD_TARGET_LIGHT), psnames (SFNT glyph names) and the
 * smooth renderer. The Type 1 / CFF / CID / PFR / Type 42 / Windows FNT / PCF / BDF drivers, their PostScript
 * helpers, and the monochrome / SDF / SVG renderers are not registered, so the linker drops their code. */
FT_USE_MODULE( FT_Module_Class, autofit_module_class )
FT_USE_MODULE( FT_Driver_ClassRec, tt_driver_class )
FT_USE_MODULE( FT_Module_Class, psnames_module_class )
FT_USE_MODULE( FT_Module_Class, sfnt_module_class )
FT_USE_MODULE( FT_Renderer_Class, ft_smooth_renderer_class )
