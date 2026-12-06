#include "I2C_driver.h"
#include <stdint.h>

#ifndef BTF
#define BTF  2
#endif
#ifndef BUSY
#define BUSY 1                     /* SR2 bit 1 */
#endif

#define TIMEOUT 200000UL
#define ALL_ERR_FLAGS ((1u << AF) | (1u << OVR) | (1u << ARLO) | (1u << BERR))

static i2c_packet_t * volatile current_packet = 0;

/* debug: inspect these in gdb */
volatile uint32_t dbg_sr1, dbg_flag, dbg_fail_count;
/* dbg_flag: flag number = error while waiting for that flag,
   |0x100 = timeout waiting for that flag, 0x200 = BUSY stuck before START */

static void bus_delay(void) {
  for (volatile int i = 0; i < 200; i++)
    ;
}

static void i2c_configure(void) {
  I2C_CR1 &= ~(1u << 0);           // PE off while configuring

  I2C_CR2   = 8;                   // FREQ = 8 MHz (HSI), no interrupts
  I2C_CCR   = 40;                  // standard mode, 100 kHz
  I2C_TRISE = 9;                   // (1000 ns / 125 ns) + 1
  I2C_OAR1  = (1u << 14);          // bit 14 must be kept at 1

  I2C_CR1 |= (1u << 0);            // PE on
  I2C_CR1 |= (1u << 10);           // ACK on
}

/* Free a slave that holds SDA low, issue a STOP, then reset and
   reconfigure the peripheral (fixes the F1 false-BUSY problem). */
static void i2c_bus_recover(void) {
  I2C_CR1 &= ~(1u << 0);                          // PE off

  // PB6/PB7: general-purpose open-drain output, 50 MHz (nibble 0x7)
  GPIOB_CRL &= ~((0xFUL << (4 * SCL)) | (0xFUL << (4 * SDA)));
  GPIOB_CRL |=  ((0x7UL << (4 * SCL)) | (0x7UL << (4 * SDA)));
  GPIOB_BSRR = (1u << SCL) | (1u << SDA);         // release both lines high
  bus_delay();

  // up to 9 clocks until the slave releases SDA
  for (int i = 0; i < 9 && !(GPIOB_IDR & (1u << SDA)); i++) {
    GPIOB_BSRR = (1u << (SCL + 16)); bus_delay(); // SCL low
    GPIOB_BSRR = (1u << SCL);        bus_delay(); // SCL high
  }

  // STOP condition: SDA low -> high while SCL is high
  GPIOB_BSRR = (1u << (SDA + 16)); bus_delay();
  GPIOB_BSRR = (1u << SCL);        bus_delay();
  GPIOB_BSRR = (1u << SDA);        bus_delay();

  // back to alternate-function open-drain
  GPIOB_CRL |= ((0xFUL << (4 * SCL)) | (0xFUL << (4 * SDA)));

  I2C_CR1 |=  (1u << 15);                         // SWRST
  I2C_CR1 &= ~(1u << 15);
  i2c_configure();
}

void init_i2c(void) {
  RCC_APB1ENR |= (1u << I2C_1_EN);
  RCC_APB2ENR |= (1u << IOPBEN);
  i2c_bus_recover();                              // also configures the peripheral
}

static void clear_errors(void) {
  I2C_SR1 = ~ALL_ERR_FLAGS;                       // rc_w0 flags: write 0 to clear
}

static void release_bus(void) {
  I2C_CR1 |= (1u << STOP_BUS);
  uint32_t t = TIMEOUT;
  while ((I2C_CR1 & (1u << STOP_BUS)) && --t)
    ;
}

static void set_error(errors_t e) {
  current_packet->last_error = e;
}

// Wait for an SR1 flag. Returns 0 on success, -1 on error or timeout.
static int wait_flag(uint32_t flag) {
  uint32_t t = TIMEOUT;
  while (!(I2C_SR1 & (1u << flag))) {
    uint32_t sr1 = I2C_SR1;
    if (sr1 & ALL_ERR_FLAGS) {
      dbg_sr1 = sr1; dbg_flag = flag; dbg_fail_count++;
      if      (sr1 & (1u << AF))   set_error(AF_ERR);
      else if (sr1 & (1u << ARLO)) set_error(ARLO_ERR);
      else if (sr1 & (1u << OVR))  set_error(OVR_ERR);
      else                         set_error(BERR_ERR);
      clear_errors();
      release_bus();
      return -1;
    }
    if (--t == 0) {
      dbg_sr1 = I2C_SR1; dbg_flag = flag | 0x100; dbg_fail_count++;
      set_error(BERR_ERR);                        // timeout
      i2c_bus_recover();
      return -1;
    }
  }
  return 0;
}

static int start_bus(void) {
  uint32_t t = TIMEOUT;
  while ((I2C_SR2 & (1u << BUSY)) && --t)         // wait for a free bus
    ;
  if (t == 0) {
    dbg_sr1 = I2C_SR1; dbg_flag = 0x200; dbg_fail_count++;
    set_error(BERR_ERR);
    i2c_bus_recover();
    return -1;
  }
  I2C_CR1 |= (1u << START_BUS);
  return wait_flag(SB);
}

static int send_address(uint8_t address) {
  I2C_DR = (uint32_t)(address << 1);              // write mode (bit 0 = 0)
  if (wait_flag(ADDR) != 0) return -1;
  (void)I2C_SR1;                                  // read SR1 then SR2 clears ADDR
  (void)I2C_SR2;
  return 0;
}

static int send_the_byte(uint8_t byte) {
  if (wait_flag(TXE) != 0) return -1;
  I2C_DR = byte;
  return 0;
}

void send_playload(i2c_packet_t **sending) {
  current_packet = *sending;
  current_packet->last_error = NO_ERR;

  if (start_bus() != 0) return;
  if (send_address(current_packet->address) != 0) return;

  for (uint16_t i = 0; i < current_packet->playload_len; i++) {
    if (send_the_byte(current_packet->playload[i]) != 0) return;
  }

  if (wait_flag(BTF) != 0) return;                // last byte fully shifted out
  release_bus();                                  // STOP, wait until sent
}

// Unused while polling (ITERREN and the NVIC line are off).
// Kept so the vector table still links.
void I2C_ERR_IRQ(void) {
  clear_errors();
}