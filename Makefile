obj-m += ili9341_driver.o

all: module dt
	echo Builded Device Tree Overlay and kernel module

module:
	make -C /lib/modules/$(shell uname -r)/build M=$(PWD) modules
dt: ili9341_overlay.dts
	dtc -@ -I dts -O dtb -o ili9341_overlay.dtbo ili9341_overlay.dts
clean:
	make -C /lib/modules/$(shell uname -r)/build M=$(PWD) clean
	rm -rf ili9341_overlay.dtbo