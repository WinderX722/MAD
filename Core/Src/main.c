/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"
#include "adc.h"
#include "spi.h"
#include "tim.h"
#include "gpio.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */

/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdlib.h>
#include "ILI9341_STM32_Driver.h"
#include "ILI9341_GFX.h"
#include "adc.h"

typedef enum {
    STATE_START,
    STATE_SELECT,
    STATE_PLAYING,
    STATE_RESULT
} GameState;

typedef struct {
    uint16_t r;
    uint16_t g;
    uint16_t b;
} ComboLightColor; /* RGB channels normalized to 0..1000. */

volatile GameState current_state = STATE_START;
volatile bool state_changed = true;

// ตัวแปร Debounce และเมนู
uint32_t last_button_press = 0;
uint8_t selected_song = 0;

// แฟล็กสำหรับรับค่าปุ่มกดจาก Interrupt มาประมวลผลใน Main
volatile bool btn_pressed[4] = {false, false, false, false};

uint32_t score = 0;
uint32_t combo = 0;
uint32_t max_combo = 0;
uint32_t feedback_until = 0;
uint32_t start_time = 0;
volatile uint32_t global_time = 0;
#define MAX_NOTES 35
#define NOTE_AREA_TOP 100
typedef struct {
    uint32_t hit_time;
    uint8_t lane;
    bool active;
    bool hit;
    int16_t y;
    int16_t last_y;
} Note;

Note beatmap[MAX_NOTES];
int note_count = 0;

/* Written before TIM4 starts; read by TIM4 interrupt. */
volatile float fall_speed = 0.15f;
const int16_t HIT_LINE_Y = 280;
/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */
#define PERFECT_WINDOW_MS 100
#define GREAT_WINDOW_MS   150
#define COMBO_BORDER_WIDTH 3
#define NOTE_DRAW_BOTTOM 320
/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/

/* USER CODE BEGIN PV */
static uint16_t speed_percent = 100;
static uint16_t displayed_speed = 0;
static volatile bool combo_border_enabled = true;
static bool combo_border_valid = false;
static uint16_t combo_border_color = BLACK;
static uint32_t combo_preview_started = 0;
/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
static void MPU_Config(void);
/* USER CODE BEGIN PFP */

/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */
static ComboLightColor Combo_Light_Color(uint32_t streak, uint32_t total)
{
    ComboLightColor color = {0, 0, 0};
    if (streak == 0U || total == 0U)
        return color;

    if (streak > total) streak = total;

    /* Percentage with two decimal places: 0..10000 means 0..100%. */
    uint32_t percent_x100 = (uint32_t)(((uint64_t)streak * 10000U) / total);
    uint16_t brightness = (uint16_t)(300U + (700U * percent_x100) / 10000U);

    if (percent_x100 <= 3333U)
        color.g = brightness;
    else if (percent_x100 <= 6666U)
        color.g = color.b = brightness;
    else
        color.r = color.b = brightness;

    return color;
}

static void Combo_Border_Draw(ComboLightColor light)
{
    uint16_t color = BLACK;
    if (combo_border_enabled)
        color = (uint16_t)((((uint32_t)light.r * 31U / 1000U) << 11)
                         | (((uint32_t)light.g * 63U / 1000U) << 5)
                         | ((uint32_t)light.b * 31U / 1000U));

    if (combo_border_valid && color == combo_border_color)
        return;

    /* Only the left/right edges; no horizontal bars. */
    ILI9341_Draw_Rectangle(0, 0, COMBO_BORDER_WIDTH, 320, color);
    ILI9341_Draw_Rectangle(240 - COMBO_BORDER_WIDTH, 0,
                          COMBO_BORDER_WIDTH, 320, color);

    combo_border_color = color;
    combo_border_valid = true;
}

static void Combo_Border_Update(void)
{
    Combo_Border_Draw(Combo_Light_Color(combo,
        note_count > 0 ? (uint32_t)note_count : 0U));
}

static void Speed_ReadADC(void)
{
    static uint32_t last_read = 0;
    static float filtered_adc = 0.0f;
    static bool initialized = false;

    uint32_t now = HAL_GetTick();

    /* Sample at most once every 50 ms. */
    if (initialized && (uint32_t)(now - last_read) < 50U)
        return;

    last_read = now;

    if (HAL_ADC_Start(&hadc1) != HAL_OK)
        return;

    if (HAL_ADC_PollForConversion(&hadc1, 2U) != HAL_OK)
    {
        HAL_ADC_Stop(&hadc1);
        return;  /* Keep the previous setting on failure. */
    }

    uint32_t raw = HAL_ADC_GetValue(&hadc1);
    HAL_ADC_Stop(&hadc1);

    if (!initialized)
    {
        filtered_adc = (float)raw;
        initialized = true;
    }
    else
    {
        /* Smooth noise from the potentiometer. */
        filtered_adc += 0.25f * ((float)raw - filtered_adc);
    }

    /* 0..4095 -> 75..200%, in steps of 5%. */
    uint32_t filtered = (uint32_t)(filtered_adc + 0.5f);
    uint32_t step = (filtered * 25U + 2047U) / 4095U;

    speed_percent = (uint16_t)(75U + step * 5U);
}

static void Speed_Draw(void)
{
    if (displayed_speed == speed_percent)
        return;

    char text[24];

    /* Integer formatting: no printf float support needed. */
    snprintf(text, sizeof(text), "SPEED: %u.%02ux",
             (unsigned int)(speed_percent / 100U),
             (unsigned int)(speed_percent % 100U));

    ILI9341_Draw_Filled_Rectangle_Coord(
        20, 195, 225, 225, BLACK);

    ILI9341_Draw_Text(text, 30, 200, YELLOW, 2, BLACK);

    displayed_speed = speed_percent;
}

void Load_Song(int song_index) {
    uint32_t time = 2000; // วินาทีที่ 2 เริ่มมีโน้ตตก

    if (song_index == 0) {
        note_count = 30; // เพลงที่ 1
        for(int i = 0; i < note_count; i++) {
            beatmap[i].hit_time = time;
            beatmap[i].lane = i % 4; // โน้ตวน 0, 1, 2, 3
            beatmap[i].active = false;
            beatmap[i].hit = false;
            beatmap[i].y = -20;
            beatmap[i].last_y = -20;
            time += 500; // ความเร็วตกปกติ
        }
    } else {
        note_count = 35; // เพลงที่ 2 (โน้ตเยอะขึ้น เร็วขึ้น)
        for(int i = 0; i < note_count; i++) {
            beatmap[i].hit_time = time;
            beatmap[i].lane = (i * 3) % 4; // โน้ตสลับไปมา 0, 3, 2, 1
            beatmap[i].active = false;
            beatmap[i].hit = false;
            beatmap[i].y = -20;
            beatmap[i].last_y = -20;
            time += 400; // เร็วขึ้น (โน้ตถี่ขึ้น)
        }
    }
}
void Update_Combo_Display(void)
{
    char combo_buf[20];

    // ลบพื้นที่ Combo เดิม
    ILI9341_Draw_Filled_Rectangle_Coord(
        5, 35, 150, 60, BLACK
    );

    sprintf(combo_buf, "COMBO: %lu", combo);

    ILI9341_Draw_Text(
        combo_buf,
        5,
        35,
        WHITE,
        2,
        BLACK
    );
}
void Show_Hit_Feedback(const char *text)
{
    uint16_t color = WHITE;

    if (strcmp(text, "PERFECT!") == 0)
    {
        color = YELLOW;
    }
    else if (strcmp(text, "GREAT!") == 0)
    {
        color = GREEN;
    }
    else if (strcmp(text, "MISS!") == 0)
    {
        color = RED;
    }

    // ลบข้อความเก่า
    ILI9341_Draw_Filled_Rectangle_Coord(
        40, 65, 200, 95, BLACK
    );

    // คำนวณ X ให้อยู่กลางจอ
    uint16_t text_width = strlen(text) * 12;
    uint16_t x = (240 - text_width) / 2;

    ILI9341_Draw_Text(
        text,
        x,
        70,
        color,
        2,
        BLACK
    );

    feedback_until = HAL_GetTick() + 1000;
}
void RGB_SetColor(uint16_t r, uint16_t g, uint16_t b)
{
    __HAL_TIM_SET_COMPARE(&htim3, TIM_CHANNEL_1, r);
    __HAL_TIM_SET_COMPARE(&htim3, TIM_CHANNEL_2, g);
    __HAL_TIM_SET_COMPARE(&htim3, TIM_CHANNEL_4, b);
}
static void Combo_LED_Draw(ComboLightColor light)
{
    uint32_t period = __HAL_TIM_GET_AUTORELOAD(&htim3) + 1U;
    RGB_SetColor((uint16_t)(light.r * period / 1000U),
                 (uint16_t)(light.g * period / 1000U),
                 (uint16_t)(light.b * period / 1000U));
}

void Update_RGB_By_Combo(uint32_t current_combo)
{
    Combo_LED_Draw(Combo_Light_Color(current_combo,
        note_count > 0 ? (uint32_t)note_count : 0U));
}

static void Combo_Preview_Update(void)
{
    ComboLightColor light = {0, 0, 0};
    if (combo_border_enabled)
    {
        /* Preview all three colors without changing the real score/combo. */
        static const uint32_t preview_percent[] = {20U, 50U, 85U};
        uint32_t stage = ((uint32_t)(HAL_GetTick() - combo_preview_started)
                          / 800U) % 3U;
        light = Combo_Light_Color(preview_percent[stage], 100U);
    }
    Combo_Border_Draw(light);
    Combo_LED_Draw(light);
}
/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */

  /* USER CODE END 1 */

  /* MPU Configuration--------------------------------------------------------*/
  MPU_Config();

  /* Enable the CPU Cache */

  /* Enable I-Cache---------------------------------------------------------*/
  SCB_EnableICache();

  /* Enable D-Cache---------------------------------------------------------*/
  SCB_EnableDCache();

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();

  /* USER CODE BEGIN Init */

  /* USER CODE END Init */

  /* Configure the system clock */
  SystemClock_Config();

  /* USER CODE BEGIN SysInit */

  /* USER CODE END SysInit */

  /* Initialize all configured peripherals */
  MX_GPIO_Init();
  MX_SPI5_Init();
  MX_TIM2_Init();
  MX_TIM4_Init();
  MX_TIM3_Init();
  MX_ADC1_Init();
  /* USER CODE BEGIN 2 */
  ILI9341_Init(); // เริ่มต้นจอ LCD
  ILI9341_Set_Rotation(SCREEN_VERTICAL_1); // ตั้งจอแนวตั้ง
  ILI9341_Fill_Screen(BLACK); // ถมจอดำ
  HAL_TIM_PWM_Start(&htim3, TIM_CHANNEL_1);
  HAL_TIM_PWM_Start(&htim3, TIM_CHANNEL_2);
  HAL_TIM_PWM_Start(&htim3, TIM_CHANNEL_4);
  RGB_SetColor(0, 0, 0);
  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
	  if (state_changed) {
	          state_changed = false;
	          ILI9341_Fill_Screen(BLACK);
	          combo_border_valid = false;

	          if (current_state == STATE_START) {
	              // MAD RHYTHM (10 ตัวอักษร Size 3 = กว้าง 180px) -> X=(240-180)/2 = 30
	              ILI9341_Draw_Text("MAD RHYTHM", 30, 100, WHITE, 3, BLACK);
	              ILI9341_Draw_Text("PRESS TO START", 36, 160, GREEN, 2, BLACK);
	              RGB_SetColor(0, 0, 0);
	          }
	          else if (current_state == STATE_SELECT) {
	        	  displayed_speed = 0;  /* Redraw after the screen is cleared. */
	              combo_preview_started = HAL_GetTick();

	              ILI9341_Draw_Text("SELECT SONG", 54, 30, YELLOW, 2, BLACK);

	              if (selected_song == 0) {
	                  ILI9341_Draw_Text("> 1. Pattern Song 1", 10, 100, CYAN, 2, BLACK);
	                  ILI9341_Draw_Text("  2. Pattern Song 2", 10, 140, WHITE, 2, BLACK);
	              } else {
	                  ILI9341_Draw_Text("  1. Pattern Song 1", 10, 100, WHITE, 2, BLACK);
	                  ILI9341_Draw_Text("> 2. Pattern Song 2", 10, 140, CYAN, 2, BLACK);
	              }

	              ILI9341_Draw_Text("Btn1:OK 2:Dn 3:Up", 18, 250, GREEN, 2, BLACK);
	              ILI9341_Draw_Text(
	                  combo_border_enabled ? "Btn4: EDGE ON" : "Btn4: EDGE OFF",
	                  30, 230, combo_border_enabled ? CYAN : WHITE, 2, BLACK);
	          }
	          else if (current_state == STATE_PLAYING) {
	              score = 0;
	              combo = 0;
	              max_combo = 0;
	              feedback_until = 0;

	              fall_speed = 0.15f * ((float)speed_percent / 100.0f);

	              Load_Song(selected_song);

	              for(int i = 0; i < 4; i++)
	                  btn_pressed[i] = false;

	              global_time = 0;

	              HAL_TIM_Base_Start_IT(&htim4);

	              Update_Combo_Display();
	              Update_RGB_By_Combo(combo);

	              ILI9341_Draw_Horizontal_Line(
	                  COMBO_BORDER_WIDTH,
	                  HIT_LINE_Y,
	                  240 - 2 * COMBO_BORDER_WIDTH,
	                  RED
	              );
	          }
	          else if (current_state == STATE_RESULT) {
	        	  HAL_TIM_Base_Stop_IT(&htim4);
	              RGB_SetColor(0, 0, 0);
	              char buf[32];
	              ILI9341_Draw_Text("RESULT", 84, 40, YELLOW, 2, BLACK);

	              sprintf(buf, "SCORE: %lu", score);
	              ILI9341_Draw_Text(buf, 30, 100, WHITE, 2, BLACK);

	              sprintf(buf, "MAX COMBO: %lu", max_combo);
	              ILI9341_Draw_Text(buf, 30, 140, WHITE, 2, BLACK);

	              ILI9341_Draw_Text("PRESS TO RETURN", 30, 240, GREEN, 2, BLACK);
	          }
	      }

	  if (current_state == STATE_SELECT)
	  {
	      Speed_ReadADC();
	      Speed_Draw();
	      Combo_Preview_Update();
	  }

	  if (current_state == STATE_PLAYING) {
		  if (feedback_until != 0 &&
		      HAL_GetTick() >= feedback_until)
		  {
		      ILI9341_Draw_Filled_Rectangle_Coord(
		          40, 65, 200, 95, BLACK
		      );

		      feedback_until = 0;
		  }
	          bool all_notes_done = true;

	          // --- ส่วนที่ 1: ตรวจสอบการกดปุ่ม (EXTI) ---
	          for (int lane = 0; lane < 4; lane++) {
	              if (btn_pressed[lane]) {
	                  btn_pressed[lane] = false;
	                  for (int i = 0; i < note_count; i++) {
	                      if (beatmap[i].lane == lane && !beatmap[i].hit && beatmap[i].active) {
	                          // เปลี่ยนจาก current_time เป็น global_time
	                          int32_t time_diff = abs((int32_t)beatmap[i].hit_time - (int32_t)global_time);

	                          /* Ignore presses outside the hit window; keep the note. */
	                          if (time_diff > GREAT_WINDOW_MS) {
	                              continue;
	                          }

	                          if (time_diff <= PERFECT_WINDOW_MS) {
	                              score += 100;
	                              combo++;

	                              Show_Hit_Feedback("PERFECT!");

	                              if (combo > max_combo)
	                                  max_combo = combo;

	                              Update_RGB_By_Combo(combo);
	                          }
	                          else if (time_diff <= GREAT_WINDOW_MS) {
	                              score += 50;
	                              combo++;

	                              Show_Hit_Feedback("GREAT!");

	                              if (combo > max_combo)
	                                  max_combo = combo;

	                              Update_RGB_By_Combo(combo);
	                          }
	                          Update_Combo_Display();

	                          	beatmap[i].hit = true;
	                          	beatmap[i].active = false;

	                          	// ลบตัวโน้ตออกจากหน้าจออย่างปลอดภัย
	                          	uint16_t x_pos = 20 + (beatmap[i].lane * 55);
	                          	int16_t clear_top = beatmap[i].last_y;

	                          	if (clear_top < NOTE_AREA_TOP)
	                          	    clear_top = NOTE_AREA_TOP;
	                          	int16_t clear_bottom = beatmap[i].last_y + 15;
	                          	if (clear_bottom > NOTE_DRAW_BOTTOM) clear_bottom = NOTE_DRAW_BOTTOM;

	                          	if (clear_bottom >= 0 && clear_top <= clear_bottom) {
	                          	    ILI9341_Draw_Filled_Rectangle_Coord(x_pos, clear_top, x_pos + 40, clear_bottom, BLACK);
	                          	   }
	                          	break; // ทำลายลูปเพื่อจัดการโน้ตทีละตัว
	                      }
	                  }
	              }
	          }


	          // --- ส่วนที่ 2: อัปเดตตำแหน่งของตัวโน้ต ---
	                    for (int i = 0; i < note_count; i++) {
	                        if (!beatmap[i].hit) {
	                            all_notes_done = false;

	                            int32_t time_to_hit = (int32_t)beatmap[i].hit_time - (int32_t)global_time;
	                            if (time_to_hit * fall_speed <= HIT_LINE_Y + 20) {
	                                beatmap[i].active = true;
	                            }

	                            int16_t current_y = beatmap[i].y;

	                            // เริ่มวาดเมื่อปลายโน้ตโผล่พ้นขอบบนจอ (current_y + 15 >= 0)
	                            if (beatmap[i].active &&
	                                current_y + 15 >= NOTE_AREA_TOP &&
	                                current_y < NOTE_DRAW_BOTTOM) {
	                                uint16_t x_pos = 20 + (beatmap[i].lane * 55);

	                                if (current_y != beatmap[i].last_y) {

	                                    // 1. ลบเฉพาะ "ส่วนหาง" ที่ลอยผ่านมาแล้ว
	                                    if (current_y > beatmap[i].last_y) {
	                                        int16_t clear_top = (beatmap[i].last_y < 0) ? 0 : beatmap[i].last_y;

	                                        // [แก้บักตรงนี้] สั่งลบกินพื้นที่ลงมาเผื่อ 1 พิกเซล เพื่อบังคับให้ไลบรารีทำงานเสมอ
	                                        int16_t clear_bottom = current_y + 1;

	                                        // เคลียร์ความยาวไม่เกินขนาดของตัวโน้ต
	                                        if (clear_bottom > beatmap[i].last_y + 15) {
	                                            clear_bottom = beatmap[i].last_y + 15;
	                                        }
	                                        if (clear_bottom > NOTE_DRAW_BOTTOM) clear_bottom = NOTE_DRAW_BOTTOM;

	                                        if (clear_bottom >= 0 && clear_top <= clear_bottom) {
	                                            ILI9341_Draw_Filled_Rectangle_Coord(x_pos, clear_top, x_pos + 40, clear_bottom, BLACK);
	                                        }
	                                    }

	                                    // 2. วาดตัวโน้ตใหม่ (วาดทับลงไปเลย)
	                                    int16_t draw_y = current_y;

	                                    if (draw_y < NOTE_AREA_TOP)
	                                        draw_y = NOTE_AREA_TOP;
	                                    int16_t y_bottom = (current_y + 15 < NOTE_DRAW_BOTTOM)
	                                        ? current_y + 15 : NOTE_DRAW_BOTTOM;
	                                    ILI9341_Draw_Filled_Rectangle_Coord(x_pos, draw_y, x_pos + 40, y_bottom, CYAN);

	                                    beatmap[i].last_y = current_y;
	                                }
	                            }

	                            // Expire the note when the late hit window closes.
	                            if (time_to_hit < -GREAT_WINDOW_MS && beatmap[i].active) {
	                                beatmap[i].hit = true;
	                                beatmap[i].active = false;

	                                combo = 0;

	                                Show_Hit_Feedback("MISS!");

	                                Update_Combo_Display();
	                                Update_RGB_By_Combo(combo);

	                                uint16_t x_pos = 20 + (beatmap[i].lane * 55);
	                                int16_t clear_top = beatmap[i].last_y;

	                                if (clear_top < NOTE_AREA_TOP)
	                                    clear_top = NOTE_AREA_TOP;
	                                int16_t clear_bottom = beatmap[i].last_y + 15;
	                                if (clear_bottom > NOTE_DRAW_BOTTOM) clear_bottom = NOTE_DRAW_BOTTOM;

	                                if (clear_bottom >= 0 && clear_top <= clear_bottom) {
	                                    ILI9341_Draw_Filled_Rectangle_Coord(x_pos, clear_top, x_pos + 40, clear_bottom, BLACK);
	                                }
	                            }
	                        }
	                    }

	                    // วาดเส้น Hit Line ซ้ำเพื่อปิดรอยแหว่ง
	                    ILI9341_Draw_Horizontal_Line(COMBO_BORDER_WIDTH, HIT_LINE_Y,
	                        240 - 2 * COMBO_BORDER_WIDTH, RED);

	                    char score_buf[20];
	                    sprintf(score_buf, "SCORE:%06lu", score);
	                    ILI9341_Draw_Text(score_buf, 5, 10, WHITE, 2, BLACK);

	                    Update_Combo_Display();
	                    Combo_Border_Update();

	                    if (all_notes_done) {
	                        current_state = STATE_RESULT;
	                        state_changed = true;
	                    }

	      }

	      HAL_Delay(10);
	    }



  /* USER CODE END 3 */
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /** Configure the main internal regulator output voltage
  */
  __HAL_RCC_PWR_CLK_ENABLE();
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSI;
  RCC_OscInitStruct.HSIState = RCC_HSI_ON;
  RCC_OscInitStruct.HSICalibrationValue = RCC_HSICALIBRATION_DEFAULT;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSI;
  RCC_OscInitStruct.PLL.PLLM = 8;
  RCC_OscInitStruct.PLL.PLLN = 200;
  RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV2;
  RCC_OscInitStruct.PLL.PLLQ = 2;
  RCC_OscInitStruct.PLL.PLLR = 2;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Activate the Over-Drive mode
  */
  if (HAL_PWREx_EnableOverDrive() != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV4;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV2;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_6) != HAL_OK)
  {
    Error_Handler();
  }
}

/* USER CODE BEGIN 4 */

void HAL_GPIO_EXTI_Callback(uint16_t GPIO_Pin) {
    uint32_t now = HAL_GetTick();
    if (now - last_button_press < 200) {
        return; // ป้องกันปุ่มเบิ้ล (Debounce 200ms)
    }
    last_button_press = now;

    // ** เปลี่ยน GPIO_PIN_x เป็นขาจริงของคุณ **
    uint8_t btn = 255;
    if (GPIO_Pin == GPIO_PIN_4) btn = 0;
    else if (GPIO_Pin == GPIO_PIN_3) btn = 1;
    else if (GPIO_Pin == GPIO_PIN_1) btn = 2;
    else if (GPIO_Pin == GPIO_PIN_0) btn = 3;

    if (btn == 255) return;

    if (current_state == STATE_START) {
        current_state = STATE_SELECT;
        state_changed = true;
    }
    else if (current_state == STATE_SELECT) {
        if (btn == 1) { // ลง
            selected_song = 1;
            state_changed = true;
        } else if (btn == 2) { // ขึ้น
            selected_song = 0;
            state_changed = true;
        } else if (btn == 0) { // ยืนยัน
            current_state = STATE_PLAYING;
            state_changed = true;

        } else if (btn == 3) {
            combo_border_enabled = !combo_border_enabled;
            state_changed = true;
        }
    }
    else if (current_state == STATE_RESULT) {
        current_state = STATE_SELECT;
        state_changed = true;
    }
    else if (current_state == STATE_PLAYING) {

        // แจ้งบอกลูป Main ว่าเลนนี้ถูกกดแล้ว
        btn_pressed[btn] = true;
    }
}

void HAL_TIM_PeriodElapsedCallback(TIM_HandleTypeDef *htim) {
    if (htim->Instance == TIM4) { // ตรวจสอบว่าเป็น Timer ที่เราใช้
        if (current_state == STATE_PLAYING) {
            // 1. อัปเดตตัวแปรเวลาของระบบ Global Time[cite: 3]
            global_time++;

            // 2. คำนวณตำแหน่งใหม่ของตัวโน้ต[cite: 3]
            for (int i = 0; i < note_count; i++) {
                if (!beatmap[i].hit && beatmap[i].active) {
                    int32_t time_diff = (int32_t)beatmap[i].hit_time - (int32_t)global_time;
                    beatmap[i].y = HIT_LINE_Y - (int16_t)(time_diff * fall_speed);
                }
            }
            // 3. เคลียร์ค่าสถานะ Interrupt (HAL จัดการให้โดยอัตโนมัติเมื่อจบฟังก์ชันนี้)[cite: 3]
        }
    }
}

/* USER CODE END 4 */

 /* MPU Configuration */

void MPU_Config(void)
{
  MPU_Region_InitTypeDef MPU_InitStruct = {0};

  /* Disables the MPU */
  HAL_MPU_Disable();

  /** Initializes and configures the Region and the memory to be protected
  */
  MPU_InitStruct.Enable = MPU_REGION_ENABLE;
  MPU_InitStruct.Number = MPU_REGION_NUMBER0;
  MPU_InitStruct.BaseAddress = 0x0;
  MPU_InitStruct.Size = MPU_REGION_SIZE_4GB;
  MPU_InitStruct.SubRegionDisable = 0x87;
  MPU_InitStruct.TypeExtField = MPU_TEX_LEVEL0;
  MPU_InitStruct.AccessPermission = MPU_REGION_NO_ACCESS;
  MPU_InitStruct.DisableExec = MPU_INSTRUCTION_ACCESS_DISABLE;
  MPU_InitStruct.IsShareable = MPU_ACCESS_SHAREABLE;
  MPU_InitStruct.IsCacheable = MPU_ACCESS_NOT_CACHEABLE;
  MPU_InitStruct.IsBufferable = MPU_ACCESS_NOT_BUFFERABLE;

  HAL_MPU_ConfigRegion(&MPU_InitStruct);
  /* Enables the MPU */
  HAL_MPU_Enable(MPU_PRIVILEGED_DEFAULT);

}

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();
  while (1)
  {
  }
  /* USER CODE END Error_Handler_Debug */
}
#ifdef USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
