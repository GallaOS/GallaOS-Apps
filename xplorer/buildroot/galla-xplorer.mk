GALLA_XPLORER_VERSION = main
GALLA_XPLORER_SITE = https://github.com/GallaOS/GallaOS-Ketchup.git
GALLA_XPLORER_SITE_METHOD = git
GALLA_XPLORER_GIT_SUBMODULES = NO
GALLA_XPLORER_DEPENDENCIES = sdl2
GALLA_XPLORER_MZ = -DMINIZ_NO_ARCHIVE_WRITING_APIS -DMINIZ_NO_ZLIB_APIS

define GALLA_XPLORER_BUILD_CMDS
	$(TARGET_CC) $(TARGET_CFLAGS) -O2 -w -ffunction-sections -fdata-sections $(GALLA_XPLORER_MZ) -c -o $(@D)/miniz.o $(@D)/xplorer/src/miniz.c
	$(TARGET_CC) $(TARGET_CFLAGS) -O2 -ffunction-sections -fdata-sections $(GALLA_XPLORER_MZ) $$($(STAGING_DIR)/usr/bin/sdl2-config --cflags) -I$(@D)/xplorer/src -o $(@D)/galla-xplorer $(@D)/xplorer/src/galla-xplorer.c $(@D)/miniz.o $$($(STAGING_DIR)/usr/bin/sdl2-config --libs) -lm -Wl,--gc-sections $(TARGET_LDFLAGS)
endef

# the launcher goes to /usr/share/galla/apps; S30galla-roms copies it to ROMS:/galla/apps when it is not there yet
define GALLA_XPLORER_INSTALL_TARGET_CMDS
	$(INSTALL) -D -m 0755 $(@D)/galla-xplorer $(TARGET_DIR)/usr/bin/galla-xplorer
	$(INSTALL) -D -m 0755 $(@D)/xplorer/galla-xplorer.sh "$(TARGET_DIR)/usr/share/galla/apps/Galla Xplorer.sh"
endef

$(eval $(generic-package))
