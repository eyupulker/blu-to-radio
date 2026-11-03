#include "spp_console.h"

#include <Arduino.h>
#include <string.h>

#include "esp_spp_api.h"
#include "freertos/queue.h"

namespace {
constexpr size_t kLineMax = 160;  // 'rds text' + 64 characters of UTF-8
struct Line {
  char text[kLineMax];
};

volatile uint32_t s_handle = 0;
QueueHandle_t s_lines = nullptr;
char s_acc[kLineMax];
size_t s_acc_len = 0;
const char *s_name = "BT-FM console";

// Runs in the Bluetooth stack's task: only collect lines here; commands are
// executed by the console task so slow ones (like `rf`) never block Bluetooth.
void on_spp(esp_spp_cb_event_t event, esp_spp_cb_param_t *param) {
  switch (event) {
    case ESP_SPP_INIT_EVT:
      // No extra authentication on top of the existing pairing: many Android terminal
      // apps connect "insecurely" and fail with "read failed, socket might closed"
      // otherwise (this matches Arduino's BluetoothSerial).
      Serial.printf("[spp] init status %d\n", param->init.status);
      esp_spp_start_srv(ESP_SPP_SEC_NONE, ESP_SPP_ROLE_SLAVE, 0, s_name);
      break;
    case ESP_SPP_START_EVT:
      Serial.printf("[spp] server %s (channel %d)\n", param->start.status == ESP_SPP_SUCCESS ? "ready" : "FAILED",
                    param->start.scn);
      break;
    case ESP_SPP_SRV_OPEN_EVT:
      s_handle = param->srv_open.handle;
      Serial.println("[spp] phone console connected");
      {
        static const char hello[] = "BT-FM console ready. Type 'help'.\r\n";
        esp_spp_write(s_handle, sizeof(hello) - 1, (uint8_t *)hello);
      }
      break;
    case ESP_SPP_CLOSE_EVT:
      if (param->close.handle == s_handle) s_handle = 0;
      Serial.println("[spp] phone console closed");
      break;
    case ESP_SPP_DATA_IND_EVT:
      for (int i = 0; i < param->data_ind.len; i++) {
        const char c = (char)param->data_ind.data[i];
        if (c == '\r' || c == '\n') {
          if (s_acc_len) {
            Line l;
            memcpy(l.text, s_acc, s_acc_len);
            l.text[s_acc_len] = 0;
            xQueueSend(s_lines, &l, 0);
            s_acc_len = 0;
          }
        } else if (s_acc_len < kLineMax - 1) {
          s_acc[s_acc_len++] = c;
        }
      }
      break;
    default:
      break;
  }
}

class SppPrint : public Print {
 public:
  size_t write(uint8_t c) override {
    buf_[len_++] = c;
    if (c == '\n' || len_ == sizeof(buf_)) flush();
    return 1;
  }
  void flush() override {
    // esp_spp_write copies the data, so the buffer can be reused right away.
    if (len_ && s_handle) esp_spp_write(s_handle, len_, buf_);
    len_ = 0;
  }

 private:
  uint8_t buf_[200];
  size_t len_ = 0;
};
SppPrint s_out;
}  // namespace

void spp_console_begin(const char *service_name) {
  s_name = service_name;
  s_lines = xQueueCreate(8, sizeof(Line));
  if (esp_spp_register_callback(on_spp) != ESP_OK || esp_spp_init(ESP_SPP_MODE_CB) != ESP_OK)
    Serial.println("[spp] init failed; phone console unavailable");
}

bool spp_console_read_line(char *buf, size_t size) {
  Line l;
  if (!s_lines || xQueueReceive(s_lines, &l, 0) != pdTRUE) return false;
  strlcpy(buf, l.text, size);
  return true;
}

Print &spp_out() { return s_out; }
bool spp_console_connected() { return s_handle != 0; }
