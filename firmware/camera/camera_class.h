#include "esp_camera.h"
#include "camera_pins.h"

// wrapper class for the camera
struct LEDConfig {
  ledc_timer_t ledc_timer = LEDC_TIMER_0;
  ledc_channel_t ledc_channel = LEDC_CHANNEL_0;
};

struct PinConfig {
  int pin_d7 = Y9_GPIO_NUM; // parallel pipeline to get image to host
  int pin_d6 = Y8_GPIO_NUM;
  int pin_d5 = Y7_GPIO_NUM;
  int pin_d4 = Y6_GPIO_NUM;
  int pin_d3 = Y5_GPIO_NUM;
  int pin_d2 = Y4_GPIO_NUM;
  int pin_d1 = Y3_GPIO_NUM;
  int pin_d0 = Y2_GPIO_NUM;
  int pin_xclk = XCLK_GPIO_NUM; // host -> cam clock
  int pin_pclk = PCLK_GPIO_NUM; // cam -> host clock
  int pin_vsync = VSYNC_GPIO_NUM; // vsync
  int pin_href = HREF_GPIO_NUM; // is transmitting a row
  int pin_sscb_sda = SIOD_GPIO_NUM;
  int pin_sscb_scl = SIOC_GPIO_NUM;
  int pin_pwdn = PWDN_GPIO_NUM;
  int pin_reset = RESET_GPIO_NUM;
};

struct ImageConfig {
  pixformat_t pixel_format = PIXFORMAT_YUV422;       /*!< Format of the pixel data: PIXFORMAT_ + YUV422|GRAYSCALE|RGB565|JPEG  */
  framesize_t frame_size = FRAMESIZE_XGA;         /*!< Size of the output image: FRAMESIZE_ + QVGA|CIF|VGA|SVGA|XGA|SXGA|UXGA  */
  int xclk_freq_hz = 10000000;               /*!< Frequency of XCLK signal, in Hz. */
};

struct MemoryConfig {
  camera_grab_mode_t grab_mode = CAMERA_GRAB_LATEST;
  camera_fb_location_t fb_location = CAMERA_FB_IN_PSRAM;
  size_t fb_count = 2;
};

struct JpegFrame {
  uint8_t *data = nullptr;
  size_t len = 0;
  bool ok = false;

  void release() {
    free(data);
    data = nullptr;
    len = 0;
    ok = false;
  }
};

class Camera{
private:
  camera_config_t config;
  bool initialized = false;
  void setLedConfig(LEDConfig led){
    config.ledc_channel = led.ledc_channel;
    config.ledc_timer = led.ledc_timer;
  }
  void setPinConfig(PinConfig pin){
    config.pin_d0 = pin.pin_d0;
    config.pin_d1 = pin.pin_d1;
    config.pin_d2 = pin.pin_d2;
    config.pin_d3 = pin.pin_d3;
    config.pin_d4 = pin.pin_d4;
    config.pin_d5 = pin.pin_d5;
    config.pin_d6 = pin.pin_d6;
    config.pin_d7 = pin.pin_d7;
    config.pin_xclk = pin.pin_xclk;
    config.pin_pclk = pin.pin_pclk;
    config.pin_vsync = pin.pin_vsync;
    config.pin_href = pin.pin_href;
    config.pin_sscb_sda = pin.pin_sscb_sda;
    config.pin_sscb_scl = pin.pin_sscb_scl;
    config.pin_pwdn = pin.pin_pwdn;
    config.pin_reset = pin.pin_reset;
  }
  void setImageConfig(ImageConfig image){
    config.xclk_freq_hz = image.xclk_freq_hz;
    config.frame_size = image.frame_size;
    config.pixel_format = image.pixel_format;
  }
  void setMemoryConfig(MemoryConfig memory){
    config.grab_mode = memory.grab_mode;
    config.fb_location = memory.fb_location;
    config.fb_count = memory.fb_count;
  }

  void setupConfig(LEDConfig led, PinConfig pin, ImageConfig image, MemoryConfig memory){
    config = {};
    setLedConfig(led);
    setPinConfig(pin);
    setImageConfig(image);
    setMemoryConfig(memory);
  }

  bool initCamera(){
    esp_err_t err = esp_camera_init(&config);

    if (err != ESP_OK) {
      Serial.printf("Camera init failed with error 0x%x", err);
      return false;
    }

    initialized = true;
    return true;
  }
public:
  Camera(LEDConfig led, PinConfig pin, ImageConfig image, MemoryConfig memory){
    setupConfig(led,pin,image,memory);
  }

  Camera() : Camera(LEDConfig{}, PinConfig{}, ImageConfig{}, MemoryConfig{}) {}

  bool begin(){
    return initCamera();
  }

  JpegFrame captureSnapshot(int quality = 12) {
    JpegFrame out;
    if (!initialized) return out;

    if (quality < 0) quality = 0;
    if (quality > 100) quality = 100;

    camera_fb_t *fb = esp_camera_fb_get();
    if (!fb) return out;

    // esp32-camera fmt2jpg(): quality is 0..100, higher = better quality and a larger file.
    // (gateway_v1 clamped to 63 and described it as lower = better; check against the
    // library version you build with.)
    out.ok = fmt2jpg(
        fb->buf,
        fb->len,
        fb->width,
        fb->height,
        fb->format,
        quality,
        &out.data,
        &out.len
    );

    esp_camera_fb_return(fb);

    

    if (!out.ok && out.data) {
      out.release();
    }
    return out;
  }
};