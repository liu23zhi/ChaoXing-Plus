#ifndef CX_NATIVE_DIAGNOSTIC_NOTICE_H
#define CX_NATIVE_DIAGNOSTIC_NOTICE_H

/* Both Windows modes pin each notice separately. Only exact device consent
   supersedes an old local opt-out. Exam consent is checked per script.
   2026-12-31 修订：新增包含脱敏异常类型与仅限本客户端自身脚本调用帧告知的 v1.0 摘要。
   2027-01-02 修订：新增 Windows 考试模式辅助设备（CH552）芯片唯一标识 SN 上报告知的当前 v1.0 摘要。 */
#define CX_BROWSER_STACK_HASH "e0bb36c7b810eaf011e86c0b5fb42da833bcc7ae618eddc034990416990542c7"
#define CX_EXAM_AUX_DEVICE_HASH "9e404caaa8c9a65b0362d0d2dc86e701848d38bcd8c1c26fd28ccc991f5c8a13"
#define CX_EXAM_STACK_HASH "87971b0901e36873c4fff36cfa8df2fa04c3104554562a3752a4c2274385c2f1"
#define CX_BROWSER_IMAGE_HASH "3a13741efc8aeef0c0192394b463a64576d7893552e8ae65289a0b0ab890f79c"
#define CX_EXAM_IMAGE_HASH "97460f1b71be4b5b45c69d735559416a7b8fc3b500331ab02f0f3fd9e8131746"
#define CX_BROWSER_NOTICE_HASH "b09a5964931fc6b8086e8c3f67d5af778bdea668130782f4b74501e642b0bac0"
#define CX_EXAM_NOTICE_HASH "6a855f29b3c3fcbf05f517d721493baeff46d5251a840de76a1014ab382aa4d3"
#define CX_AUTO_DIAGNOSTIC_HASH "3f4434fa3d06ba0dc285ed3ad9cafa27b4046440c4e11a788f57de9eac643ca0"
#define CX_PREVIOUS_AUTO_DIAGNOSTIC_HASH "30c6544c1425ede959e7ce6f5611990a67e7f2c83665e0b6f328d8c567caa305"

#endif
