#include "Battery.hpp"
#include "PinConfig.h"
#include "driver/gpio.h"
#include "esp_rom_sys.h"

namespace v2::sensors {
namespace {
// Single master, open drain. A high level releases the line to its pull-up.
constexpr auto sda=gpio_num_t(pins::battery_soft.sda);
constexpr auto scl=gpio_num_t(pins::battery_soft.scl);
static_assert(sda!=scl && GPIO_IS_VALID_OUTPUT_GPIO(sda) && GPIO_IS_VALID_OUTPUT_GPIO(scl));
// Leave at least 10 us per half-cycle, including repeated START and STOP.
void pause_bit() { esp_rom_delay_us(10); }
uint8_t levels() { return 4 | (gpio_get_level(scl)<<1) | gpio_get_level(sda); }
bool high()
{
    gpio_set_level(scl,1);
    for (unsigned i=0;i<100;++i) {
        if (gpio_get_level(scl)) { pause_bit(); return true; }
        esp_rom_delay_us(2);
    }
    return false;
}
esp_err_t start()
{
    gpio_set_level(sda,1);
    pause_bit();
    if (!high() || !gpio_get_level(sda)) return ESP_ERR_TIMEOUT;
    gpio_set_level(sda,0);
    pause_bit();
    gpio_set_level(scl,0);
    return ESP_OK;
}
esp_err_t pulse(bool release, bool *bit=nullptr)
{
    gpio_set_level(sda,release);
    pause_bit();
    if (!high()) return ESP_ERR_TIMEOUT;
    if (bit) *bit=gpio_get_level(sda);
    gpio_set_level(scl,0);
    esp_rom_delay_us(2);
    return ESP_OK;
}
esp_err_t send(uint8_t byte)
{
    for (int i=7;i>=0;--i)
        if (pulse((byte>>i)&1)!=ESP_OK) return ESP_ERR_TIMEOUT;
    bool nack=false;
    if (pulse(true,&nack)!=ESP_OK) return ESP_ERR_TIMEOUT;
    return nack ? ESP_ERR_NOT_FOUND : ESP_OK;
}
esp_err_t receive(uint16_t &word,bool last)
{
    for (int i=0;i<8;++i) {
        bool bit=false;
        if (pulse(true,&bit)!=ESP_OK) return ESP_ERR_TIMEOUT;
        word=(word<<1)|bit;
    }
    return pulse(last);
}
}
esp_err_t Battery::reg(PowerDetail &d,uint8_t index,uint16_t &out)
{
    uint16_t word=0;
    d.reg_index=index;
    d.stage=InaStage::Start;
    auto e=start();
    if (e!=ESP_OK) { d.lines=levels(); return e; }
    d.stage=InaStage::Address;
    e=send(pins::ina226<<1);
    if (e==ESP_OK) { d.stage=InaStage::Register; e=send(index); }
    if (e==ESP_OK) { d.stage=InaStage::Restart; e=start(); }
    if (e==ESP_OK) { d.stage=InaStage::ReadAddress; e=send((pins::ina226<<1)|1); }
    if (e==ESP_OK) d.stage=InaStage::ReadData;
    if (e==ESP_OK) e=receive(word,false);
    if (e==ESP_OK) e=receive(word,true);
    // STOP even after NACK. Release both lines on a stuck clock.
    gpio_set_level(scl,0);
    gpio_set_level(sda,0);
    pause_bit();
    const bool released=high();
    gpio_set_level(sda,1);
    pause_bit();
    d.lines=levels();
    if (e==ESP_OK && (!released || d.lines!=7)) {
        d.stage=InaStage::Stop;
        e=ESP_ERR_TIMEOUT;
    }
    if (e==ESP_OK) out=word;
    return e;
}
esp_err_t Battery::sample(PowerDetail &d, Values &values)
{
    d.stage=InaStage::Pins;
    d.lines=0;
    if (!opened) {
        gpio_config_t cfg{};
        cfg.pin_bit_mask=(1ULL<<sda)|(1ULL<<scl);
        cfg.mode=GPIO_MODE_INPUT_OUTPUT_OD;
        cfg.pull_up_en=GPIO_PULLUP_ENABLE;
        gpio_set_level(sda,1);
        gpio_set_level(scl,1);
        auto err=gpio_config(&cfg);
        if (err!=ESP_OK) return err;
        opened=true;
    }
    // Read only. Use the shunt drop directly, independent of the CAL register.
    if (!verified_left) {
        d.manufacturer=d.die=d.config=0;
        auto e=reg(d,0xfe,d.manufacturer);
        if (e==ESP_OK) e=reg(d,0xff,d.die);
        if (e!=ESP_OK) return e;
        d.stage=InaStage::Identity;
        if (d.manufacturer!=0x5449 || (d.die & 0xfff0)!=0x2260) return ESP_ERR_INVALID_RESPONSE;
        e=reg(d,0,d.config);
        if (e!=ESP_OK) return e;
        d.stage=InaStage::Mode;
        if ((d.config&7)!=7) return ESP_ERR_INVALID_STATE;
        verified_left=60;
    }
    uint16_t voltage=0,drop=0;
    auto e=reg(d,2,voltage);
    if (e==ESP_OK) e=reg(d,1,drop);
    if (e!=ESP_OK) return e;
    d.shunt_mv=int16_t(drop)*0.0025f;
    values.volts=voltage*0.00125f;
    values.amps=d.shunt_mv/pins::shunt_milliohm;
    values.watts=values.amps*values.volts;
    --verified_left;
    d.last_volts=values.volts;
    d.last_amps=values.amps;
    d.last_watts=values.watts;
    if (!d.samples || values.volts<d.min_v) d.min_v=values.volts;
    if (!d.samples || values.volts>d.max_v) d.max_v=values.volts;
    ++d.samples;
    d.stage=InaStage::Ready;
    return ESP_OK;
}
esp_err_t Battery::close()
{
    invalidate();
    if (!opened) return ESP_OK;
    gpio_set_level(scl,1);
    gpio_set_level(sda,1);
    const auto a=gpio_reset_pin(sda);
    const auto b=gpio_reset_pin(scl);
    if (a==ESP_OK && b==ESP_OK) opened=false;
    return a!=ESP_OK ? a : b;
}
}
