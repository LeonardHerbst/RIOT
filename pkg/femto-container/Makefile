PKG_NAME    = femto-container
PKG_VERSION = 7e7d9da12c151d81d9e6068a7ee0c82ba327d3bc
PKG_URL     = git@github.com:LeonardHerbst/Femto-Container.git
PKG_LICENSE = apache

PKG_SOURCE_LOCAL = $(RIOTBASE)/../femto-container

include $(RIOTBASE)/pkg/pkg.mk

all:
	$(QQ)"$(MAKE)" -C $(PKG_SOURCE_DIR)/src -f $(PKG_DIR)/Makefile.femto MODULE=$(PKG_NAME)
