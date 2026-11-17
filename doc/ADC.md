| 建议界面名称          | 固件命令中的位置   | 示例值/命令                     | PS回调及解析变量                         |
| --------------------- | ------------------ | ------------------------------- | ---------------------------------------- |
| ADC每通道保存率（Hz） | ADC:CONF第1项F     | 1000000，每路1 MS/s             | AdcScpi_Configure中的f，uint32_t         |
| 每逻辑帧每通道点数    | ADC:CONF第2项N     | 50000                           | 同一回调中的n，uint32_t                  |
| 每通道总保存点数      | ADC:CONF第3项TOTAL | 100000；0表示持续记录           | 同一回调中的total，uint64_t              |
| 数据源                | ADC:CONF第4项MODE  | 真实ADC=0；FPGA测试码=1         | 同一回调中的m，uint32_t                  |
| 应用ADC参数按钮       | 合并上述4项        | ADC:CONF 1000000,50000,100000,1 | AdcScpi_Configure→AdcUpload_Configure    |
| 接收端网口下拉框      | ADC:NET的第1项     | ADC:NET 1                       | AdcScpi_Receiver中的p→AdcUpload_Receiver |
| UDP源端口输入框       | ADC:PORT第1项      | 5000                            | AdcScpi_Ports中的s                       |
| UDP目的端口输入框     | ADC:PORT第2项      | 8080                            | 同一回调中的d                            |
| 应用UDP端口按钮       | 合并上述2项        | ADC:PORT 5000,8080              | AdcScpi_Ports→AdcUpload_Ports            |
| 开始ADC采集上传按钮   | 无参数             | ADC:START                       | AdcScpi_Start→AdcUpload_Start            |
| 停止ADC采集上传按钮   | 无参数             | ADC:STOP                        | AdcScpi_Stop→AdcUpload_Stop              |
| 清除ADC采集错误按钮   | 无参数             | ADC:CLEAR                       | AdcScpi_Clear→AdcUpload_Clear            |
| 查询ADC状态按钮       | 无参数，带问号     | ADC:STATUS?                     | AdcScpi_Status→AdcUpload_Status          |