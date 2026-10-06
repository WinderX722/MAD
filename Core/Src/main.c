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

typedef enum {
    STATE_START,
    STATE_SELECT,
    STATE_PLAYING,
    STATE_RESULT
} GameState;

GameState current_state = STATE_START;
bool state_changed = true;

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

const float FALL_SPEED = 0.15f;
const int16_t HIT_LINE_Y = 280;
/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */

/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/

/* USER CODE BEGIN PV */

/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
static void MPU_Config(void);
/* USER CODE BEGIN PFP */

/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */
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
void Update_RGB_By_Combo(uint32_t combo)
{
    if (combo == 0)
    {
        RGB_SetColor(0, 0, 0);
        return;
    }

    uint32_t section = note_count / 3;

    if (section < 1)
        section = 1;

    // ช่วงที่ 1 : เขียว
    if (combo <= section)
    {
        uint16_t brightness;

        if (section == 1)
            brightness = 500;
        else
            brightness = 150 + ((combo - 1) * 350) / (section - 1);

        RGB_SetColor(0, brightness, 50);
    }

    // ช่วงที่ 2 : ฟ้า
    else if (combo <= section * 2)
    {
        uint32_t local_combo = combo - section;
        uint16_t brightness;

        if (section == 1)
            brightness = 800;
        else
            brightness = 300 + ((local_combo - 1) * 600) / (section - 1);

        RGB_SetColor(0, brightness, brightness);
    }

    // ช่วงที่ 3 : ม่วง
    else
    {
        uint32_t local_combo = combo - (section * 2);
        uint16_t brightness;

        if (section == 1)
            brightness = 1000;
        else
            brightness = 400 + ((local_combo - 1) * 600) / (section - 1);

        RGB_SetColor(brightness, 0, brightness);
    }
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
  MX_TIM3_Init();
  MX_TIM4_Init();
  HAL_TIM_PWM_Start(&htim3, TIM_CHANNEL_1);
  HAL_TIM_PWM_Start(&htim3, TIM_CHANNEL_2);
  HAL_TIM_PWM_Start(&htim3, TIM_CHANNEL_4);

  RGB_SetColor(0, 0, 0);
  /* USER CODE BEGIN 2 */
  ILI9341_Init(); // เริ่มต้นจอ LCD
    ILI9341_Set_Rotation(SCREEN_VERTICAL_1); // ตั้งจอแนวตั้ง
    ILI9341_Fill_Screen(BLACK); // ถมจอดำ
  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
	  if (state_changed) {
	          ILI9341_Fill_Screen(BLACK);
	          state_changed = false;

	          if (current_state == STATE_START) {
	              // MAD RHYTHM (10 ตัวอักษร Size 3 = กว้าง 180px) -> X=(240-180)/2 = 30
	              ILI9341_Draw_Text("MAD RHYTHM", 30, 100, WHITE, 3, BLACK);
	              // PRESS TO START (14 ตัวอักษร Size 2 = กว้าง 168px) -> X=(240-168)/2 = 36
	              ILI9341_Draw_Text("PRESS TO START", 36, 160, GREEN, 2, BLACK);
	          }
	          else if (current_state == STATE_SELECT) {
	              ILI9341_Draw_Text("SELECT SONG", 54, 30, YELLOW, 2, BLACK);

	              if (selected_song == 0) {
	                  ILI9341_Draw_Text("> 1. Pattern Song 1", 10, 100, CYAN, 2, BLACK);
	                  ILI9341_Draw_Text("  2. Pattern Song 2", 10, 140, WHITE, 2, BLACK);
	              } else {
	                  ILI9341_Draw_Text("  1. Pattern Song 1", 10, 100, WHITE, 2, BLACK);
	                  ILI9341_Draw_Text("> 2. Pattern Song 2", 10, 140, CYAN, 2, BLACK);
	              }

	              ILI9341_Draw_Text("Btn1:OK 2:Dn 3:Up", 18, 250, GREEN, 2, BLACK);
	          }
	          else if (current_state == STATE_PLAYING) {
	              score = 0;
	              combo = 0;
	              max_combo = 0;
	              feedback_until = 0;

	              Load_Song(selected_song);

	              for(int i = 0; i < 4; i++)
	                  btn_pressed[i] = false;

	              global_time = 0;

	              HAL_TIM_Base_Start_IT(&htim4);

	              Update_Combo_Display();
	              Update_RGB_By_Combo(combo);

	              ILI9341_Draw_Horizontal_Line(
	                  0,
	                  HIT_LINE_Y,
	                  240,
	                  RED
	              );
	          }
	          else if (current_state == STATE_RESULT) {
	        	  HAL_TIM_Base_Stop_IT(&htim4);
	              char buf[32];
	              ILI9341_Draw_Text("RESULT", 84, 40, YELLOW, 2, BLACK);

	              sprintf(buf, "SCORE: %lu", score);
	              ILI9341_Draw_Text(buf, 30, 100, WHITE, 2, BLACK);

	              sprintf(buf, "MAX COMBO: %lu", max_combo);
	              ILI9341_Draw_Text(buf, 30, 140, WHITE, 2, BLACK);

	              ILI9341_Draw_Text("PRESS TO RETURN", 30, 240, GREEN, 2, BLACK);
	          }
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


	                          if (time_diff <= 100) {
	                              score += 100;
	                              combo++;

	                              Show_Hit_Feedback("PERFECT!");

	                              if (combo > max_combo)
	                                  max_combo = combo;

	                              Update_RGB_By_Combo(combo);
	                          }
	                          else if (time_diff <= 250) {
	                              score += 50;
	                              combo++;

	                              Show_Hit_Feedback("GREAT!");

	                              if (combo > max_combo)
	                                  max_combo = combo;

	                              Update_RGB_By_Combo(combo);
	                          }
	                          else {
	                              combo = 0;

	                              Show_Hit_Feedback("MISS!");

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
	                          	if (clear_bottom > 319) clear_bottom = 319;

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
	                            if (time_to_hit * FALL_SPEED <= HIT_LINE_Y + 20) {
	                                beatmap[i].active = true;
	                            }

	                            int16_t current_y = beatmap[i].y;

	                            // เริ่มวาดเมื่อปลายโน้ตโผล่พ้นขอบบนจอ (current_y + 15 >= 0)
	                            if (beatmap[i].active &&
	                                current_y + 15 >= NOTE_AREA_TOP &&
	                                current_y < 320) {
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
	                                        if (clear_bottom > 319) clear_bottom = 319;

	                                        if (clear_bottom >= 0 && clear_top <= clear_bottom) {
	                                            ILI9341_Draw_Filled_Rectangle_Coord(x_pos, clear_top, x_pos + 40, clear_bottom, BLACK);
	                                        }
	                                    }

	                                    // 2. วาดตัวโน้ตใหม่ (วาดทับลงไปเลย)
	                                    int16_t draw_y = current_y;

	                                    if (draw_y < NOTE_AREA_TOP)
	                                        draw_y = NOTE_AREA_TOP;
	                                    int16_t y_bottom = (current_y + 15 < 320) ? current_y + 15 : 319;
	                                    ILI9341_Draw_Filled_Rectangle_Coord(x_pos, draw_y, x_pos + 40, y_bottom, CYAN);

	                                    beatmap[i].last_y = current_y;
	                                }
	                            }

	                            // 3. ถ้าตัวโน้ตหลุดขอบจอล่าง
	                            if (current_y >= 320 && beatmap[i].active) {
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
	                                if (clear_bottom > 319) clear_bottom = 319;

	                                if (clear_bottom >= 0 && clear_top <= clear_bottom) {
	                                    ILI9341_Draw_Filled_Rectangle_Coord(x_pos, clear_top, x_pos + 40, clear_bottom, BLACK);
	                                }
	                            }
	                        }
	                    }

	                    // วาดเส้น Hit Line ซ้ำเพื่อปิดรอยแหว่ง
	                    ILI9341_Draw_Horizontal_Line(0, HIT_LINE_Y, 240, RED);

	                    char score_buf[20];
	                    sprintf(score_buf, "SCORE:%06lu", score);
	                    ILI9341_Draw_Text(score_buf, 5, 10, WHITE, 2, BLACK);

	                    Update_Combo_Display();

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
                    beatmap[i].y = HIT_LINE_Y - (int16_t)(time_diff * FALL_SPEED);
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
