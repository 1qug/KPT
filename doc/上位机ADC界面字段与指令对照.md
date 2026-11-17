# 上位机 ADC 界面字段与固件命令对照

核对日期：2026-11-05。对应当前 adc4_dac_40g_udp 工程。本文仅整理现有接口，不修改固件或板卡状态。

## 1. 对不上的原因

F、N、TOTAL、MODE是四个参数，不是四条命令。点击“应用ADC参数”时，将四个输入框按固定顺序合成一条命令：

```text
ADC:CONF F,N,TOTAL,MODE
```

命令名与参数之间一个空格，参数用英文逗号分隔，每条命令以换行结束。F等字母是说明用的占位符，线上发送整数，不发送这些字母。

## 2. 界面、命令及回调对应表

| 建议界面名称 | 固件命令中的位置 | 示例值/命令 | PS回调及解析变量 |
|---|---|---|---|
| ADC每通道保存率（Hz） | ADC:CONF第1项F | 1000000，每路1 MS/s | AdcScpi_Configure中的f，uint32_t |
| 每逻辑帧每通道点数 | ADC:CONF第2项N | 50000 | 同一回调中的n，uint32_t |
| 每通道总保存点数 | ADC:CONF第3项TOTAL | 100000；0表示持续记录 | 同一回调中的total，uint64_t |
| 数据源 | ADC:CONF第4项MODE | 真实ADC=0；FPGA测试码=1 | 同一回调中的m，uint32_t |
| 应用ADC参数按钮 | 合并上述4项 | ADC:CONF 1000000,50000,100000,1 | AdcScpi_Configure→AdcUpload_Configure |
| 接收端网口下拉框 | ADC:NET的第1项 | ADC:NET 1 | AdcScpi_Receiver中的p→AdcUpload_Receiver |
| UDP源端口输入框 | ADC:PORT第1项 | 5000 | AdcScpi_Ports中的s |
| UDP目的端口输入框 | ADC:PORT第2项 | 8080 | 同一回调中的d |
| 应用UDP端口按钮 | 合并上述2项 | ADC:PORT 5000,8080 | AdcScpi_Ports→AdcUpload_Ports |
| 开始ADC采集上传按钮 | 无参数 | ADC:START | AdcScpi_Start→AdcUpload_Start |
| 停止ADC采集上传按钮 | 无参数 | ADC:STOP | AdcScpi_Stop→AdcUpload_Stop |
| 清除ADC采集错误按钮 | 无参数 | ADC:CLEAR | AdcScpi_Clear→AdcUpload_Clear |
| 查询ADC状态按钮 | 无参数，带问号 | ADC:STATUS? | AdcScpi_Status→AdcUpload_Status |

“接收端网口”选择目的机箱的地址预置；FPGA仍使用QSFP0发送。当前没有通过这条命令切换FPGA物理光口的功能。

| 下拉框值 | 接收端目的IPv4 | 接收端目的MAC |
|---|---|---|
| 1 | 169.254.77.117 | 24:8A:07:75:52:20 |
| 2 | 169.254.233.121 | 24:8A:07:75:52:21 |

UDP源端口是FPGA发包使用的端口，目的端口是接收程序监听的端口。两者均与PS TCP控制端口5003独立。IP地址不能代替端口号。

## 3. 字段的准确含义

- F：每路每秒保留多少个样点。硬件ADC仍为5 GS/s，F控制抽点保存率，不重配ADC采样时钟。若界面显示MS/s，发送前乘1000000并转换为整数Hz。
- N：每路多少点组成一个逻辑帧。四路同一时刻的一组数据为4×16 bit=8字节，N=50000时一逻辑帧净数据为400000字节。它会再分成多个UDP包，不能把界面标签写成“单UDP包点数”；当前每UDP包最多176组样点。
- TOTAL：每路本次总共保留多少点；0为连续记录。若界面使用记录时长T秒，发送前计算TOTAL=F×T，建议检查结果为整数；有限记录结束不等于接收端已经完成磁盘写入。
- MODE：0上传真实ADC，1上传FPGA测试码。四路同时记录，当前没有单独选通某一路的命令。

F和N必须大于0，N最大1048576。TOTAL按64位无符号整数处理，不要用32位有符号整数保存。

| N范围 | F最大值（Hz） |
|---|---:|
| 1..7 | 10000000 |
| 8..31 | 25000000 |
| 32..175 | 100000000 |
| 176..1023 | 450000000 |
| 1024..1048576 | 500000000 |

上述为当前固件准入限制，不代表接收端已经通过对应落盘速度测试。

## 4. 上位机按钮流程

1. 沿用现有TCP控制通道连接192.168.1.102:5003，ADC命令也通过该通道发送。
2. 接收端先启动40G UDP接收程序，监听对应目的端口。
3. 空闲时选择接收端网口、应用UDP端口，再应用ADC参数。三条设置命令各自发送并等待返回，不并发发送。
4. 查询状态，确认初始化成功、配置有效、光链路和ADC数据域就绪、无错误，再允许启动。
5. 点击“开始ADC采集上传”发送ADC:START。配置成功本身不启动采集。
6. TOTAL非0时达到总点数自动结束；TOTAL=0时等待ADC:STOP。STOP在逻辑帧边界结束采集，并排空在途数据，不是即时丢弃当前帧。
7. 修改配置前先停止，并查询确认空闲和在途数据排空；空闲时才使用ADC:CLEAR清除PL采集错误。

原界面的DAC“单次/连续/停止”和雷达带宽、脉宽、载频、采样频率、PRI保持原用途；新增ADC控件单独连接上述ADC命令。不要把旧DAC采样频率输入框直接当成ADC保存率。

## 5. 可以直接联调的一组值

界面填写：保存率1000000 Hz、每帧点数50000、总点数100000、数据源“测试码”、接收端网口1、UDP源5000、目的8080。

依次发送，下面每行实际末尾加LF换行：

```text
ADC:STATUS?
ADC:NET 1
ADC:PORT 5000,8080
ADC:CONF 1000000,50000,100000,1
ADC:START
ADC:STATUS?
```

结果：每路1 MS/s，记录0.1秒，每路100000点，形成2个逻辑帧，四路净样点800000字节（不含协议头）。本例验证数字上传和分帧；真实ADC选择MODE=0，保存率应按实际信号的分析需求确定。

## 6. TCP封装保持原协议

以上是TCP载荷中的SCPI文本，不是新增UDP控制报文。现有TCP接收函数先解析8字节帧头：

| 字节偏移 | 内容 |
|---|---|
| 0..1 | 总帧长，uint16大端，包含8字节帧头和文本长度 |
| 2..3 | 类型，uint16大端；SCPI命令必须为1，波形文件数据为0 |
| 4..7 | 原4字节序号字段；当前type=1分支不使用其值，沿用已有封装 |
| 8起 | ASCII命令文本，末尾换行 |

请复用原上位机发送其他SCPI命令的封装函数，只替换文本内容。不要把这些命令按type=0的COE文件数据发送，也不要直接绕过原帧头发送裸文本。

## 7. 返回结果与界面显示

示意返回（查询时各计数随实际运行变化）：

```text
ADC rc=0 status=0x00000031 error=0 net=0x00000001 cfg_seq=4 capture=0 F=1000000 N=50000 mode=1 points=0 packets=0
```

- rc：本次调用的结果。设置命令rc=0表示写入、提交及PS内部PL生效参数核对通过；查询命令本身rc=0不代表链路已建立，还要看status/error。
- error：PL采集错误码。0表示未报告PL采集错误。
- cfg_seq：成功提交配置的序号。NET、PORT、CONF均会提交配置，因此序号可能分别增加；它不是数据帧号。
- capture：采集记录编号；不是逻辑帧号。
- F/N/mode：当前PL生效配置。points是每路已选择的样点组数，packets是UDP包计数。
- 空闲status=0x21：配置和ADC数据域就绪，但光链路未建立。空闲status=0x31：配置、光链路及ADC数据域就绪。不能仅凭TCP已连接就显示ADC链路就绪。
- ADC unavailable：底层ADC初始化未通过；不能用CLEAR或测试码模式绕过。

当前STATUS没有逐项输出TOTAL、源/目的IP/MAC及UDP端口。设置时固件内部会核对PL生效寄存器，但如果上位机需要将这些字段全部显示成“设备真实回读值”，需要扩展状态返回，不能把本地输入值冒充设备回读。

## 8. 给PL/PS同事核对的信号名称

ADC AXI基址0x800E0000；下表地址为相对偏移。上位机无需直接写这些寄存器，由PS转换和提交。

| 界面字段 | AdcUpload_Configure参数 | PL抽点模块输入 | 暂存寄存器 | 生效回读寄存器 |
|---|---|---|---|---|
| F | f/save_hz | sampler.save_hz | 0x20 | 0x80 |
| N | n/frame_points | sampler.frame_points | 0x24 | 0x84 |
| TOTAL | total/total_points | sampler.total_points | 低32位0x28，高32位0x2C | 低32位0x88，高32位0x8C |
| MODE | pattern | sampler.test_pattern | 0x4C | 0xAC |
| UDP源/目的端口 | src_port/dst_port | packetizer.src_port/dst_port | 0x48，高16位源、低16位目的 | 0xA8，相同排列 |

完整链路：SCPI-port.c命令表→adc_scpi.c解析参数→adc_upload.c转换/AXI提交/生效核对→adc_capture_axi.sv配置跨域→adc_sparse_vector.sv抽点→adc_udp_packetizer.sv分帧发包。

代码入口：ps/src/SCPI-port.c第107行起；ps/src/adc_scpi.c第12/21/28行；ps/src/adc_upload.c第80/108/117行。数据接收解析和写盘仍由对端软件完成。
