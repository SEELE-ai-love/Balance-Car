#ifndef HC_SR04_H
#define HC_SR04_H

/* PA12 -> TRIG, PA11 <- ECHO（经电平转换）。先初始化，再启动 TIM1。 */
void HC_SR04_Init(void);
void HC_SR04_Tick1ms(void);

/* 主循环读取最近一次完成的测量。单位 cm，首次测量前或无效时返回 -1。 */
float HC_SR04_GetDistance(void);

#endif
