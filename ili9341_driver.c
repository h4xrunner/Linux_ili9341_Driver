#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/spi/spi.h>
#include <linux/fb.h>
#include <linux/mm.h>
#include <linux/uaccess.h>
#include <linux/gpio.h>
#include <linux/delay.h>
#include <linux/vmalloc.h>
#include <linux/of_gpio.h>
#include <linux/of_device.h>
#include <linux/workqueue.h>
#include <linux/spinlock.h>

#define DRIVER_NAME "ili9341"
#define WIDTH 240
#define HEIGHT 320
#define BPP 16

// ILI9341 Commands
#define ILI9341_SWRESET     0x01
#define ILI9341_SLPOUT      0x11
#define ILI9341_DISPON      0x29
#define ILI9341_CASET       0x2A
#define ILI9341_PASET       0x2B
#define ILI9341_RAMWR       0x2C
#define ILI9341_MADCTL      0x36
#define ILI9341_COLMOD      0x3A
#define ILI9341_PWCTR1      0xC0
#define ILI9341_PWCTR2      0xC1
#define ILI9341_VMCTR1      0xC5
#define ILI9341_VMCTR2      0xC7
#define ILI9341_GMCTRP1     0xE0
#define ILI9341_GMCTRN1     0xE1

struct ili9341_device {
    struct spi_device *spi;
    struct fb_info *info;
    u8 *videomemory;
    u8 *txbuf;
    int reset_gpio;
    int dc_gpio;
    struct work_struct update_work;
    spinlock_t lock;
    bool update_pending;
    u32 pseudo_palette[17];
};

static void ili9341_write_cmd(struct ili9341_device *dev, u8 cmd)
{
    gpio_set_value(dev->dc_gpio, 0);  // Command mode
    spi_write(dev->spi, &cmd, 1);
}

static void ili9341_write_data(struct ili9341_device *dev, u8 data)
{
    gpio_set_value(dev->dc_gpio, 1);  // Data mode
    spi_write(dev->spi, &data, 1);
}

static void ili9341_write_data_buf(struct ili9341_device *dev, const u8 *buf, size_t len)
{
    gpio_set_value(dev->dc_gpio, 1);  // Data mode
    spi_write(dev->spi, buf, len);
}

static void ili9341_set_addr_window(struct ili9341_device *dev, 
                                   u16 x0, u16 y0, u16 x1, u16 y1)
{
    u8 data[4];
    
    // Column address set
    ili9341_write_cmd(dev, ILI9341_CASET);
    data[0] = x0 >> 8;
    data[1] = x0 & 0xFF;
    data[2] = x1 >> 8;
    data[3] = x1 & 0xFF;
    ili9341_write_data_buf(dev, data, 4);
    
    // Page address set
    ili9341_write_cmd(dev, ILI9341_PASET);
    data[0] = y0 >> 8;
    data[1] = y0 & 0xFF;
    data[2] = y1 >> 8;
    data[3] = y1 & 0xFF;
    ili9341_write_data_buf(dev, data, 4);
    
    // Memory write
    ili9341_write_cmd(dev, ILI9341_RAMWR);
}

static int ili9341_init_display(struct ili9341_device *dev)
{
    pr_info("ili9341: Initializing display\n");
    
    // Hardware reset
    gpio_set_value(dev->reset_gpio, 0);
    msleep(10);
    gpio_set_value(dev->reset_gpio, 1);
    msleep(120);
    
    // Software reset
    ili9341_write_cmd(dev, ILI9341_SWRESET);
    msleep(150);
    
    // Power Control A
    ili9341_write_cmd(dev, 0xCB);
    ili9341_write_data(dev, 0x39);
    ili9341_write_data(dev, 0x2C);
    ili9341_write_data(dev, 0x00);
    ili9341_write_data(dev, 0x34);
    ili9341_write_data(dev, 0x02);
    
    // Power Control B
    ili9341_write_cmd(dev, 0xCF);
    ili9341_write_data(dev, 0x00);
    ili9341_write_data(dev, 0xC1);
    ili9341_write_data(dev, 0x30);
    
    // Driver Timing Control A
    ili9341_write_cmd(dev, 0xE8);
    ili9341_write_data(dev, 0x85);
    ili9341_write_data(dev, 0x00);
    ili9341_write_data(dev, 0x78);
    
    // Driver Timing Control B
    ili9341_write_cmd(dev, 0xEA);
    ili9341_write_data(dev, 0x00);
    ili9341_write_data(dev, 0x00);
    
    // Power On Sequence Control
    ili9341_write_cmd(dev, 0xED);
    ili9341_write_data(dev, 0x64);
    ili9341_write_data(dev, 0x03);
    ili9341_write_data(dev, 0x12);
    ili9341_write_data(dev, 0x81);
    
    // Pump Ratio Control
    ili9341_write_cmd(dev, 0xF7);
    ili9341_write_data(dev, 0x20);
    
    // Power Control 1
    ili9341_write_cmd(dev, ILI9341_PWCTR1);
    ili9341_write_data(dev, 0x23);
    
    // Power Control 2
    ili9341_write_cmd(dev, ILI9341_PWCTR2);
    ili9341_write_data(dev, 0x10);
    
    // VCOM Control 1
    ili9341_write_cmd(dev, ILI9341_VMCTR1);
    ili9341_write_data(dev, 0x3e);
    ili9341_write_data(dev, 0x28);
    
    // VCOM Control 2
    ili9341_write_cmd(dev, ILI9341_VMCTR2);
    ili9341_write_data(dev, 0x86);
    
    // Memory Access Control
    ili9341_write_cmd(dev, ILI9341_MADCTL);
    ili9341_write_data(dev, 0x48);  // MY | MV | BGR
    
    // Pixel Format
    ili9341_write_cmd(dev, ILI9341_COLMOD);
    ili9341_write_data(dev, 0x55);  // 16-bit color
    
    // Frame Rate Control
    ili9341_write_cmd(dev, 0xB1);
    ili9341_write_data(dev, 0x00);
    ili9341_write_data(dev, 0x18);
    
    // Display Function Control
    ili9341_write_cmd(dev, 0xB6);
    ili9341_write_data(dev, 0x08);
    ili9341_write_data(dev, 0x82);
    ili9341_write_data(dev, 0x27);
    
    // Gamma Correction (Positive)
    ili9341_write_cmd(dev, ILI9341_GMCTRP1);
    ili9341_write_data(dev, 0x0F);
    ili9341_write_data(dev, 0x31);
    ili9341_write_data(dev, 0x2B);
    ili9341_write_data(dev, 0x0C);
    ili9341_write_data(dev, 0x0E);
    ili9341_write_data(dev, 0x08);
    ili9341_write_data(dev, 0x4E);
    ili9341_write_data(dev, 0xF1);
    ili9341_write_data(dev, 0x37);
    ili9341_write_data(dev, 0x07);
    ili9341_write_data(dev, 0x10);
    ili9341_write_data(dev, 0x03);
    ili9341_write_data(dev, 0x0E);
    ili9341_write_data(dev, 0x09);
    ili9341_write_data(dev, 0x00);
    
    // Gamma Correction (Negative)
    ili9341_write_cmd(dev, ILI9341_GMCTRN1);
    ili9341_write_data(dev, 0x00);
    ili9341_write_data(dev, 0x0E);
    ili9341_write_data(dev, 0x14);
    ili9341_write_data(dev, 0x03);
    ili9341_write_data(dev, 0x11);
    ili9341_write_data(dev, 0x07);
    ili9341_write_data(dev, 0x31);
    ili9341_write_data(dev, 0xC1);
    ili9341_write_data(dev, 0x48);
    ili9341_write_data(dev, 0x08);
    ili9341_write_data(dev, 0x0F);
    ili9341_write_data(dev, 0x0C);
    ili9341_write_data(dev, 0x31);
    ili9341_write_data(dev, 0x36);
    ili9341_write_data(dev, 0x0F);
    
    // Sleep out
    ili9341_write_cmd(dev, ILI9341_SLPOUT);
    msleep(120);
    
    // Display on
    ili9341_write_cmd(dev, ILI9341_DISPON);
    msleep(50);
    
    pr_info("ili9341: Display initialized\n");
    return 0;
}

static void ili9341_update_display(struct work_struct *work)
{
    struct ili9341_device *dev = container_of(work, struct ili9341_device, update_work);
    u16 *vmem16;
    u8 *txbuf;
    int x, y;
    unsigned long flags;
    
    spin_lock_irqsave(&dev->lock, flags);
    if (!dev->update_pending) {
        spin_unlock_irqrestore(&dev->lock, flags);
        return;
    }
    dev->update_pending = false;
    spin_unlock_irqrestore(&dev->lock, flags);
    
    vmem16 = (u16 *)dev->videomemory;
    txbuf = dev->txbuf;
    
    ili9341_set_addr_window(dev, 0, 0, WIDTH - 1, HEIGHT - 1);
    
    // Convert framebuffer to display format
    for (y = 0; y < HEIGHT; y++) {
        for (x = 0; x < WIDTH; x++) {
            u16 pixel = vmem16[y * WIDTH + x];
            // Convert RGB565 to BGR565 and to bytes
            u16 bgr = ((pixel & 0x001F) << 11) | (pixel & 0x07E0) | ((pixel & 0xF800) >> 11);
            txbuf[(y * WIDTH + x) * 2] = bgr >> 8;
            txbuf[(y * WIDTH + x) * 2 + 1] = bgr & 0xFF;
        }
    }
    
    // Send to display
    ili9341_write_data_buf(dev, txbuf, WIDTH * HEIGHT * 2);
}

static void ili9341_fillrect(struct fb_info *info, const struct fb_fillrect *rect)
{
    struct ili9341_device *dev = info->par;
    unsigned long flags;
    
    cfb_fillrect(info, rect);
    
    spin_lock_irqsave(&dev->lock, flags);
    if (!dev->update_pending) {
        dev->update_pending = true;
        schedule_work(&dev->update_work);
    }
    spin_unlock_irqrestore(&dev->lock, flags);
}

static void ili9341_copyarea(struct fb_info *info, const struct fb_copyarea *area)
{
    struct ili9341_device *dev = info->par;
    unsigned long flags;
    
    cfb_copyarea(info, area);
    
    spin_lock_irqsave(&dev->lock, flags);
    if (!dev->update_pending) {
        dev->update_pending = true;
        schedule_work(&dev->update_work);
    }
    spin_unlock_irqrestore(&dev->lock, flags);
}

static void ili9341_imageblit(struct fb_info *info, const struct fb_image *image)
{
    struct ili9341_device *dev = info->par;
    unsigned long flags;
    
    cfb_imageblit(info, image);
    
    spin_lock_irqsave(&dev->lock, flags);
    if (!dev->update_pending) {
        dev->update_pending = true;
        schedule_work(&dev->update_work);
    }
    spin_unlock_irqrestore(&dev->lock, flags);
}

static ssize_t ili9341_write(struct fb_info *info, const char __user *buf,
                            size_t count, loff_t *ppos)
{
    struct ili9341_device *dev = info->par;
    unsigned long flags;
    ssize_t result;
    
    result = fb_sys_write(info, buf, count, ppos);
    
    spin_lock_irqsave(&dev->lock, flags);
    if (!dev->update_pending) {
        dev->update_pending = true;
        schedule_work(&dev->update_work);
    }
    spin_unlock_irqrestore(&dev->lock, flags);
    
    return result;
}

static int ili9341_setcolreg(unsigned regno, unsigned red, unsigned green,
                            unsigned blue, unsigned transp, struct fb_info *info)
{
    u32 *pal = info->pseudo_palette;
    u32 cr = red >> (16 - info->var.red.length);
    u32 cg = green >> (16 - info->var.green.length);
    u32 cb = blue >> (16 - info->var.blue.length);
    u32 value;
    
    if (regno >= 16)
        return 1;
        
    value = (cr << info->var.red.offset) |
            (cg << info->var.green.offset) |
            (cb << info->var.blue.offset);
    if (info->var.transp.length > 0) {
        u32 ct = transp >> (16 - info->var.transp.length);
        value |= ct << info->var.transp.offset;
    }
    pal[regno] = value;
    
    return 0;
}

static struct fb_ops ili9341_ops = {
    .owner          = THIS_MODULE,
    .fb_write       = ili9341_write,
    .fb_fillrect    = ili9341_fillrect,
    .fb_copyarea    = ili9341_copyarea,
    .fb_imageblit   = ili9341_imageblit,
    .fb_setcolreg   = ili9341_setcolreg,
};

static struct fb_var_screeninfo ili9341_var = {
    .xres           = WIDTH,
    .yres           = HEIGHT,
    .xres_virtual   = WIDTH,
    .yres_virtual   = HEIGHT,
    .bits_per_pixel = BPP,
    .red            = {11, 5, 0},
    .green          = {5, 6, 0},
    .blue           = {0, 5, 0},
    .activate       = FB_ACTIVATE_NOW,
    .height         = -1,
    .width          = -1,
    .vmode          = FB_VMODE_NONINTERLACED,
};

static struct fb_fix_screeninfo ili9341_fix = {
    .id             = "ili9341",
    .type           = FB_TYPE_PACKED_PIXELS,
    .visual         = FB_VISUAL_TRUECOLOR,
    .xpanstep       = 0,
    .ypanstep       = 0,
    .ywrapstep      = 0,
    .line_length    = WIDTH * BPP / 8,
    .accel          = FB_ACCEL_NONE,
};

static int ili9341_register_framebuffer(struct ili9341_device *dev)
{
    int ret;
    int vmem_size;
    
    vmem_size = WIDTH * HEIGHT * BPP / 8;
    
    dev->videomemory = vzalloc(vmem_size);
    if (!dev->videomemory) {
        pr_err("ili9341: Failed to allocate videomemory\n");
        return -ENOMEM;
    }
    
    dev->txbuf = vzalloc(WIDTH * HEIGHT * 2);
    if (!dev->txbuf) {
        pr_err("ili9341: Failed to allocate txbuf\n");
        vfree(dev->videomemory);
        return -ENOMEM;
    }
    
    dev->info = framebuffer_alloc(0, &dev->spi->dev);
    if (!dev->info) {
        pr_err("ili9341: Failed to allocate framebuffer\n");
        vfree(dev->videomemory);
        vfree(dev->txbuf);
        return -ENOMEM;
    }
    
    dev->info->par = dev;
    dev->info->fbops = &ili9341_ops;
    dev->info->flags = FBINFO_VIRTFB;  // FBINFO_FLAG_DEFAULT kaldırıldı
    dev->info->screen_base = (char __iomem *)dev->videomemory;
    dev->info->screen_size = vmem_size;
    dev->info->fix = ili9341_fix;
    dev->info->fix.smem_start = (unsigned long)dev->videomemory;
    dev->info->fix.smem_len = vmem_size;
    dev->info->var = ili9341_var;
    dev->info->pseudo_palette = &dev->pseudo_palette;
    
    ret = register_framebuffer(dev->info);
    if (ret < 0) {
        pr_err("ili9341: Failed to register framebuffer\n");
        framebuffer_release(dev->info);
        vfree(dev->videomemory);
        vfree(dev->txbuf);
        return ret;
    }
    
    // Fill screen with blue to test
    memset(dev->videomemory, 0x1F, vmem_size);  // Blue in RGB565
    schedule_work(&dev->update_work);
    
    pr_info("ili9341: Framebuffer %s registered, mapped to 0x%lx\n",
            dev->info->fix.id, dev->info->fix.smem_start);
    
    return 0;
}

static int ili9341_probe(struct spi_device *spi)
{
    struct ili9341_device *dev;
    struct device_node *np = spi->dev.of_node;
    int ret;
    
    pr_info("ili9341: Probing device\n");
    
    dev = devm_kzalloc(&spi->dev, sizeof(*dev), GFP_KERNEL);
    if (!dev)
        return -ENOMEM;
    
    dev->spi = spi;
    spi_set_drvdata(spi, dev);
    
    // Initialize work queue and spinlock
    INIT_WORK(&dev->update_work, ili9341_update_display);
    spin_lock_init(&dev->lock);
    
    // Get GPIO pins from device tree
    dev->reset_gpio = of_get_named_gpio(np, "reset-gpios", 0);
    if (!gpio_is_valid(dev->reset_gpio)) {
        pr_err("ili9341: Invalid reset GPIO\n");
        return -EINVAL;
    }
    
    dev->dc_gpio = of_get_named_gpio(np, "dc-gpios", 0);
    if (!gpio_is_valid(dev->dc_gpio)) {
        pr_err("ili9341: Invalid DC GPIO\n");
        return -EINVAL;
    }
    
    // Request GPIOs
    ret = devm_gpio_request_one(&spi->dev, dev->reset_gpio,
                                GPIOF_OUT_INIT_HIGH, "ili9341-reset");
    if (ret) {
        pr_err("ili9341: Failed to request reset GPIO\n");
        return ret;
    }
    
    ret = devm_gpio_request_one(&spi->dev, dev->dc_gpio,
                                GPIOF_OUT_INIT_LOW, "ili9341-dc");
    if (ret) {
        pr_err("ili9341: Failed to request DC GPIO\n");
        return ret;
    }
    
    // Initialize display
    ret = ili9341_init_display(dev);
    if (ret) {
        pr_err("ili9341: Failed to initialize display\n");
        return ret;
    }
    
    // Register framebuffer
    ret = ili9341_register_framebuffer(dev);
    if (ret) {
        pr_err("ili9341: Failed to register framebuffer\n");
        return ret;
    }
    
    pr_info("ili9341: Device probed successfully\n");
    return 0;
}

// DÜZELTME: remove fonksiyonu artık void döndürüyor (kernel 6.0+)
static void ili9341_remove(struct spi_device *spi)
{
    struct ili9341_device *dev = spi_get_drvdata(spi);
    
    pr_info("ili9341: Removing device\n");
    
    if (dev->info) {
        unregister_framebuffer(dev->info);
        framebuffer_release(dev->info);
    }
    
    if (dev->videomemory)
        vfree(dev->videomemory);
    if (dev->txbuf)
        vfree(dev->txbuf);
    
    cancel_work_sync(&dev->update_work);
}

static const struct of_device_id ili9341_of_match[] = {
    { .compatible = "ilitek,ili9341" },
    {}
};
MODULE_DEVICE_TABLE(of, ili9341_of_match);

static const struct spi_device_id ili9341_ids[] = {
    { "ili9341", 0 },
    { },
};
MODULE_DEVICE_TABLE(spi, ili9341_ids);

static struct spi_driver ili9341_driver = {
    .driver = {
        .name = DRIVER_NAME,
        .of_match_table = ili9341_of_match,
    },
    .id_table = ili9341_ids,
    .probe = ili9341_probe,
    .remove = ili9341_remove,
};

module_spi_driver(ili9341_driver);

MODULE_AUTHOR("h4xrunner");
MODULE_DESCRIPTION("ILI9341 TFT LCD Framebuffer Driver");
MODULE_LICENSE("GPL");
MODULE_ALIAS("spi:ili9341");