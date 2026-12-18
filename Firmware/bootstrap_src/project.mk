OBJS += \
$(OUT_PATH)/bootstrap_main.o \
$(OUT_PATH)/bootstrap_att.o \
$(OUT_PATH)/ota.o \
$(OUT_PATH)/battery.o \
$(OUT_PATH)/led.o

$(OUT_PATH)/%.o: ./bootstrap_src/%.c
	@echo 'Building bootstrap file: $<'
	@$(TC32_COMPILER_PATH)tc32-elf-gcc $(GCC_FLAGS) $(INCLUDE_PATHS) -c -o"$@" "$<"

$(OUT_PATH)/%.o: ./src/%.c
	@echo 'Building shared file for bootstrap: $<'
	@$(TC32_COMPILER_PATH)tc32-elf-gcc $(GCC_FLAGS) $(INCLUDE_PATHS) -c -o"$@" "$<"
