# Brownout ride-through (HoloFan 0.9.30): the brownout interrupt, the guard
# task and the flash-write wrappers. The rules are lib/FanLogic/BrownoutRide.
# The wrappers need -Wl,--wrap=esp_flash_write,--wrap=esp_flash_erase_region
# (the project's CMakeLists.txt).
idf_component_register(
  SRCS "BodGuard.cpp"
  INCLUDE_DIRS "include"
  REQUIRES wcbcore esp_system esp_hw_support esp_timer spi_flash bootloader_support hal soc esp_rom)
