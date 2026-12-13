# 鑷埗璇诲啓椹卞姩锛坈rsed_rw.sys锛?
## 瀹冩槸浠€涔?
涓€涓害 200 琛岀殑 WDM 椹卞姩锛屽彧鎻愪緵涓や釜 IOCTL锛?
| IOCTL | 浣滅敤 | 璇锋眰缁撴瀯锛圡ETHOD_BUFFERED锛?|
|---|---|---|
| `0x801` | 璇荤洰鏍囪繘绋嬪唴瀛?| `{ u32 pid, u32 flags, u64 va, u64 size }` + 杈撳嚭 `size` 瀛楄妭 |
| `0x802` | 鍐欑洰鏍囪繘绋嬪唴瀛?| `{ u32 pid, u32 flags, u64 va, u64 size }` + 绱ч殢 `size` 瀛楄妭鏁版嵁 |
| `0x803` | 鎺㈡椿锛堜笉纰拌繘绋嬶級 | 鏃犺緭鍏ワ紱杈撳嚭 `{ u32 magic('CSDR'), u32 ver, u32 hdrSize, u32 maxXfer }` |

> 鍑芥暟鍙锋崲鎴愬畬鏁存帶鍒剁爜锛坄CTL_CODE(0x22, fn, METHOD_BUFFERED, FILE_ANY_ACCESS)`锛夛細
> `0x801鈫?x222004`銆乣0x802鈫?x222008`銆乣0x803鈫?x22200C`銆傛帶鍒跺彴 `mem/crsed_drv.cpp` 鐢ㄧ殑鏄畬鏁村€笺€?
- 璁惧锛歚\\.\WinCacheMgr`锛堝悕瀛楀湪 `crsed_rw.c` 椤堕儴瀹忛噷锛屽彲鏀癸級
- 瀹炵幇锛歚PsLookupProcessByProcessId` + `KeStackAttachProcess` + `RtlCopyMemory`锛坄__try/__except` 鍖呬綇锛?- 涓嶅仛椤佃蛋鏌ャ€佷笉娉ㄥ唽鍥炶皟銆佷笉 hook銆佷笉闅愯棌锛涘崟娆?鈮?MB
- 鍧忓湴鍧€鍙細杩斿洖閿欒鐮侊紙`DeviceIoControl` 澶辫触锛夛紝涓嶄細钃濆睆

## 鎬庝箞缂?
**浜戜笂缂栵紙鏈満浠€涔堥兘涓嶇敤瑁咃級**锛氬伐浣滄祦鍦?`.github/workflows/all.yml` 鐨?`driver` job锛堝崟鏂囦欢锛宍build-driver.yml` 宸插簾寮冿級

1. 鎶?`driver/` 鐩綍涓€璧蜂笂浼犲埌浠撳簱
2. Actions 鈫?**build-all** 鈫?Run workflow
3. 浜х墿 `crsed_rw-signed` 閲屾湁涓夋牱锛?   - `crsed_rw.sys`锛堝凡绛惧悕锛?   - `crsed_test.cer`锛堝叕閽ヨ瘉涔︼紝鏈満瑕佽瀹冿級
   - `crsed_test.pfx`锛堢閽ワ紝瀵嗙爜 `crsed`锛?*鐣欏湪鑷繁鎵嬮噷**锛?
宸ヤ綔娴佸厛璇?WDK 鐨?msbuild锛涘鏋?runner 涓婃病瑁?WDK 宸ョ▼鏀寔锛屼細鑷姩閫€鍒?`cl /c` + `link /DRIVER` 鐩存帴缂栵紙涓ゆ潯璺兘澶辫触浼氭槑纭姤閿欙級銆?
## 鎬庝箞鍦ㄦ湰鏈哄姞杞斤紙娴嬭瘯绛惧悕璺嚎锛?
> 鍓嶆彁锛氬畨鍏ㄥ惎鍔ㄥ叧闂紙浣犺繖鍙板凡缁忔槸鍏崇殑锛夛紝涓旀湁绠＄悊鍛樻潈闄愩€?> 浠ｄ环锛氭闈㈠彸涓嬭鍑虹幇鈥滄祴璇曟ā寮忊€濇按鍗帮紱闅忔椂鍙洖閫€銆?
```bat
:: 1) 瀵煎叆璇佷功锛堝彈淇′换鐨勬牴 + 鍙椾俊浠荤殑鍙戝竷鑰咃級
certutil -addstore Root    crsed_test.cer
certutil -addstore TrustedPublisher crsed_test.cer

:: 2) 鎵撳紑娴嬭瘯绛惧悕锛堢鐞嗗憳 cmd锛岀劧鍚庨噸鍚級
bcdedit /set testsigning on
shutdown /r /t 0

:: 3) 閲嶅惎鍚庤鏈嶅姟骞跺惎鍔?copy crsed_rw.sys C:\Windows\System32\drivers\
sc create CrsedRw type= kernel binPath= System32\drivers\crsed_rw.sys start= demand
sc start CrsedRw

:: 4) 楠岃瘉
sc query CrsedRw          :: 搴旇鏄?RUNNING
```

**瑁呭畬鍏堣窇鑷锛堜笉鐢ㄥ紑娓告垙锛?*锛?
```powershell
powershell -ExecutionPolicy Bypass -File driver\ioctl_ping.ps1
```

鍥涙鍏?OK 鎵嶇畻閫氶亾鎴愮珛锛?
| 姝ラ | 鏈熸湜杈撳嚭 | 涓嶅璇存槑浠€涔?|
|---|---|---|
| `[1/4] open` | `OK   \\.\WinCacheMgr` | err=2/3 椹卞姩娌″姞杞斤紱err=5 涓嶆槸绠＄悊鍛?|
| `[2/4] ping` | `magic='CSDR' ver=1 hdr=24 maxXfer=1048576` | 鎺у埗鐮?璁惧鍚嶄笉绗︼紝鎴栧姞杞界殑鏄棫椹卞姩 |
| `[3/4] read` | `pid=鈥?base=0x鈥?-> 'MZ'` | 璇?IOCTL 鎴栧ご甯冨眬涓嶅锛坔dr 蹇呴』鏄?24锛?|
| `[4/4] write` | `roundtrip 0x1122334455667788` | 鍐?IOCTL 涓嶉€?|

> 鑷鍙鍐?*鑷繁杩欎釜 powershell 杩涚▼**锛氳瀹冪殑 PE 澶达紝鍐欒嚜宸辩殑涓€鍧楀爢鍐呭瓨鍐嶈鍥炴瘮瀵广€?> 鍏ㄧ▼涓嶇娓告垙銆佷笉闇€瑕?BE銆佷笉浼氭敼浠讳綍鍒殑杩涚▼銆?
鍗歌浇/鍥為€€锛?
```bat
sc stop CrsedRw
sc delete CrsedRw
del C:\Windows\System32\drivers\crsed_rw.sys
bcdedit /set testsigning off
shutdown /r /t 0
```

## 鎷垮埌鍒汉鐨勭鍚嶅悗锛屽厛鑷繁楠岃繖涓夋潯

```powershell
# 1) 绛惧悕閾俱€佺鍚嶈€呫€佹湁鏁堟湡锛堢湅 NotBefore 鏄笉鏄?2015-07-29 涔嬪墠 = 鑰佷氦鍙夌鍚嶏級
Get-AuthenticodeSignature .\crsed_rw.sys | Format-List Status, StatusMessage, SignerCertificate

# 2) 鏇寸粏鐨勯摼楠岃瘉 + 鏄惁琚悐閿€锛堜細鑱旂綉鏌?CRL/OCSP锛?signtool verify /v /pa crsed_rw.sys
certutil -verify -urlfetch crsed_rw.sys

# 3) 瑁呭埌鍐呮牳鍚庣‘璁ょ鍚嶄富浣?Get-CimInstance Win32_SystemDriver | Where-Object Name -eq 'CrsedRw' | Select-Object Name, State
```

鍒よ瑕佺偣锛?
| 鐜拌薄 | 璇存槑 |
|---|---|
| `SignerCertificate.NotBefore` 鏃╀簬 **2015-07-29** | 鏄€佸紡浜ゅ弶绛惧悕璇佷功 鈫?闈犫€滃畨鍏ㄥ惎鍔ㄥ叧闂€濊繖涓緥澶栬繃 Windows 鍔犺浇 |
| `Status = Valid` 浣?`StatusMessage` 鎻愬埌 revocation | 璇佷功宸茶鍚婇攢 鈫?閲嶅惎鍚庡氨鍔犺浇涓嶄簡 |
| 绛惧悕涓讳綋鏄釜涓嶈璇嗙殑鍏徃/涓汉 | 鍙兘鏉ヨ嚜娉勯湶璇佷功锛孊E/鏉€杞寜鈥滄伓鎰忚瘉涔︹€濆悕鍗曞鐞?|
| 浣犳嬁鍒扮殑 .sys 澶у皬鍜屼綘鏈湴缂栫殑涓嶄竴鑷?| 瀵规柟鏀硅繃浣犵殑椹卞姩锛屽埆鐢?|

> 鎻愰啋锛歚signtool`/`certutil` 鍙兘璇佹槑鈥滅鍚嶅悎娉曘€佹湭琚悐閿€鈥濄€?> **瀹冭瘉鏄庝笉浜嗏€淏EDaisy 涓嶄細璁板綍鎴戔€?* 鈥斺€?閭ｆ槸鍙︿竴浠朵簨銆?
## 瀹炴祴璁板綍锛?026-12-13锛屾湰鏈猴級

浠ｇ鏂圭粰鐨勭┖鐧介┍鍔?`1.sys`锛圫HA256 `256443A8鈥?F6D`锛?0,704 B锛孠MDF 绌哄３锛屽彧瀵煎叆
`DbgPrint/DbgPrintEx/RtlCopyUnicodeString/WdfVersion*`锛屾棤璁惧銆佹棤 IOCTL锛夛細

| 椤?| 缁撴灉 |
|---|---|
| 绛惧悕鑰?| `CN=Kiosk Logix LLC`锛圙lobalSign CodeSigning CA SHA256 G2锛?|
| 璇佷功鏈夋晥鏈?| 2014-09-19 鈫?**2015-12-07锛堝凡杩囨湡锛?* |
| 浜ゅ弶璇佷功 | 甯?`Microsoft Code Verification Root` 鈫?鑰佸紡浜ゅ弶绛惧悕 |
| 鏃堕棿鎴?| DigiCert 2026 鏃堕棿鎴筹紙**鏅氫簬璇佷功鏈夋晥鏈?10 骞?*锛?|
| `Get-AuthenticodeSignature` | `UnknownError`锛氳瘉涔︿笉鍦ㄦ湁鏁堟湡鍐?|
| **`sc start` 瀹炴祴** | 鉁?**`STATE: 4 RUNNING`锛屽姞杞芥垚鍔?* |
| 绯荤粺鏃ュ織 | 鍙湁 7045锛堟甯稿畨瑁咃級锛屾棤 7000 |
| 浠ｇ爜瀹屾暣鎬ф棩蹇?| **鏃?3023**锛堟湰鏈哄悐閿€鍚嶅崟娌℃嫤瀹冿級 |

缁撹锛?*瀹夊叏鍚姩鍏抽棴鏃讹紝Windows 纭疄浼氭斁琛屸€?015-07-29 涔嬪墠绛惧彂 + 鑰佷氦鍙夌鍚嶁€濈殑椹卞姩锛?鍗充娇璇佷功鏃╁氨杩囨湡銆佹椂闂存埑鍦?10 骞翠箣鍚庛€?* 涔嬪墠"鏃堕棿鎴充笉鎴愮珛灏卞姞杞戒笉浜?鐨勬帹鏂瀹炴祴鎺ㄧ炕銆?杩樻病娴嬬殑鏄?BE 鐨勫弽搴?鈥斺€?鐢?`be_test.ps1`銆?
## 绌虹櫧绛惧悕娴嬭瘯锛堝厛鑺卞皬閽遍獙瀵规柟锛屽埆鎷跨湡椹卞姩璇曪級

鎬濊矾锛氳瀵规柟鐢?*鍚屼竴寮犺瘉涔?*绛句竴涓€滀粈涔堥兘涓嶅仛鈥濈殑椹卞姩锛坄blank_test.c`锛夛紝
鍏堢湅 Windows 璁や笉璁ゃ€丅E 鏈夋病鏈夊弽搴斻€佹潃杞潃涓嶆潃銆備笁姝ラ兘杩囧啀璋堢湡椹卞姩銆?
### 姝ラ

1. **浜戜笂缂栧嚭鏈鍚嶇殑绌虹櫧椹卞姩**
   Actions 鈫?build-driver 鈫?浜х墿閲屾壘 `blank_test_unsigned.sys` 鍜?`blank_test.sha256`
   锛堣繖涓枃浠堕噷娌℃湁浠讳綍璇诲啓鍐呭瓨鐨勪唬鐮侊紝鍙互鏀惧績缁欏鏂圭湅锛?
2. **鍙戠粰瀵规柟绛?*
   鏄庣‘瑕佹眰锛?*鐢ㄤ綘灏嗘潵瑕佺敤鐨勯偅寮犺瘉涔︾**锛屽苟涓旀妸杩欏紶璇佷功鐨?`.cer` 涓€璧风粰浣犮€?   瀵规柟濡傛灉璇粹€滀笉鑳界粰璇佷功鈥濃€斺€旈偅灏变笉蹇呭啀璋堜簡銆?
3. **绛惧洖鏉ュ厛楠岋紝鍒€ョ潃瑁?*

   ```powershell
   powershell -ExecutionPolicy Bypass -File driver\verify_sign.ps1 `
       -Path .\blank_test_signed.sys `
       -ExpectSha256 <涓婁竴姝?blank_test.sha256 閲岀殑鍊?
   ```

   | 缁撴灉 | 鍚箟 |
   |---|---|
   | `hash check: MISMATCH` | 瀵规柟鏀硅繃鏂囦欢 鈫?**鐩存帴涓㈠純** |
   | `status: NotSigned` | 娌＄涓婏紝鐧借姳閽?|
   | `NotBefore` 鏃╀簬 2015-07-29 | 鑰佷氦鍙夌鍚嶏紝闈犫€滃畨鍏ㄥ惎鍔ㄥ叧闂€濊繖涓緥澶?|
   | 鍑虹幇 revocation / CRL 瀛楁牱 | 璇佷功宸茶鍚婇攢锛岄噸鍚悗灏卞姞杞戒笉浜?|

4. **绂荤嚎娴嬶紙鍏堜笉寮€娓告垙锛?*

   ```bat
   sc create BlankSig type= kernel binPath= C:\full\path\blank_test.signed.sys start= demand
   sc start BlankSig
   sc query BlankSig        :: RUNNING = Windows 杩欏叧杩囦簡
   sc stop BlankSig
   sc delete BlankSig
   ```

5. **BE 鍦ㄧ嚎娴嬶紙鍏抽敭涓€姝ワ級**
   - 浠?Steam 姝ｅ父鍚姩娓告垙锛堣蛋 BE锛夛紝杩涗竴灞€姝ｅ紡瀵瑰眬
   - **鍦ㄥ眬鍐?*鎵ц绗?4 姝ョ殑 `sc create` + `sc start`
   - 瑙傚療 10~15 鍒嗛挓骞惰褰曪細
     - BE 鏈夋病鏈夊脊绐?/ 韪汉 / 鎺夌嚎
     - 娓告垙鏈夋病鏈夊穿銆佺郴缁熸湁娌℃湁钃濆睆
     - 榧犳爣閿洏鏄惁寮傚父锛圔E 鏈夋椂浼氶潤榛橀檺鍒惰緭鍏ワ級
   - 缁撴潫鍚庤窇涓€閬嶏細

     ```powershell
     Get-WinEvent -FilterHashtable @{LogName='System'; Id=7045,7000,7001,7026; StartTime=(Get-Date).AddHours(-1)} |
         Select-Object TimeCreated, Id, Message | Format-List
     Get-WinEvent -LogName 'Microsoft-Windows-CodeIntegrity/Operational' -MaxEvents 20 |
         Where-Object Id -eq 3023
     ```

6. **缁撹**
   - 鑳藉姞杞?+ 灞€鍐呬笉韪?鈫?杩欎釜璇佷功鈥滃綋涓嬧€濆彲鐢紝浣嗘敞鎰?BE 灏佺甯告槸寤惰繜鐨?   - 鑳藉姞杞?+ 琚涪 / 宕?鈫?杩欏氨鏄€滅鍚嶈兘杩?BE鈥濊繖鍙ヨ瘽鐨勭湡鐩革細瀹冨彧杩囦簡 Windows 閭ｅ叧

> 杩欎竴姝ユ祴鐨勬槸**璇佷功 + 鍔犺浇琛屼负**锛屼笉鏄€滆兘涓嶈兘璇诲啓鈥濄€傝鍐欐槸绗?2 姝ワ紙鐪熼┍鍔級鎵嶉獙鐨勩€?> 浣嗛『搴忓緢閲嶈锛氳瘉涔︿笉琛岀殑璇濓紝鐪熼┍鍔ㄧ浜嗕篃鐧界銆?
## 鍏充簬鈥滄壘浜虹鍚?/ 榛戠鈥濓紝杩欎簺鏄湡璇?
| 鏂瑰紡 | 瀹為檯鑳借繃鍚楋紙Win10 22H2锛?| 鑳芥椿澶氫箙 | 椋庨櫓 |
|---|---|---|---|
| **鑷 + testsigning** | 鉁?100% | 鍙浣犱笉鍔ㄥ畠灏变竴鐩存湁鏁?| 娴嬭瘯妯″紡姘村嵃锛涢儴鍒嗗弽浣滃紛鍙兘鎷掔粷鍦ㄦ祴璇曟ā寮忚繍琛?|
| 姝ｈ EV 璇佷功 + 浜ゅ弶绛惧悕 | 鉂?鍩烘湰涓嶈 | 鈥?| Win10 1607 涔嬪悗鍐呮牳椹卞姩蹇呴』鐢卞井杞锛岃€佷氦鍙夎瘉涔﹀凡杩囨湡 |
| 寰蒋 attestation / WHQL | 鉁?| 闀挎湡 | 瑕佷紒涓氳韩浠?+ EV 璇佷功 + 寰蒋璐﹀彿锛涘鎸傜被椹卞姩浼氳鎷?|
| **榛戠锛堟硠闇?鐩楃敤璇佷功锛?* | 鈿狅笍 鏈夋椂鑳?| **鍑犲ぉ鍒板嚑鍛?*锛屼竴鏃﹁瘉涔﹁鍚婇攢绔嬪埢澶辨晥 | 璇佷功鍚婇攢鍚庨┍鍔ㄧ洿鎺ュ姞杞藉け璐ワ紙灏辨槸浣犵幇鍦?R3 閭ｄ唤鐨勫澧冿級锛涙潃杞?鍙嶄綔寮婃寜鈥滃凡鐭ラ粦绛锯€濈洿鎺ユ潃锛涙硶寰嬮闄╄惤鍦ㄧ瀛椾汉韬笂 |
| **榛戠锛堟嬁鍒汉寰蒋璐﹀彿鍋?attestation锛?* | 鈿狅笍 鏈夋椂鑳?| 璐﹀彿琚皝灏卞叏搴?| 鍚屼笂锛屼笖寰蒋浼氳繛甯﹀悐閿€閭ｆ壒绛惧悕 |

涓€鍙ヨ瘽锛?*榛戠涔板埌鐨勬槸鈥滆兘璺戝嚑鍛ㄢ€濓紝涓嶆槸鈥滆В鍐抽棶棰樷€?*銆備綘鐜板湪鎵嬩笂 R3 閭ｄ唤灏辨槸榛戠鍒版湡鍚庣殑鍏稿瀷涓嬪満 鈥斺€?鏈嶅姟鑳藉缓銆侀┍鍔ㄨ `ci.dll` 鎷掔粷銆?
## 鏇寸ǔ鐨勬浛浠ｏ細鎵嬪姩鏄犲皠锛堜笉闇€瑕佷换浣曠鍚嶏級

濡傛灉涓嶆兂寮€娴嬭瘯妯″紡锛屼篃涓嶆兂杩介粦绛撅紝鍙互璧拌繖鏉¤矾锛?
1. 鐢ㄧ幇鎴愮殑 BYOVD锛坓drv锛夊綋鈥滆笍鏉库€濓紝鎶?`crsed_rw.sys` 鐨勯暅鍍?*鎵嬪伐鏄犲皠**杩涘唴鏍告睜
2. 鏄犲皠瀹岀珛鍒诲仠鎺?鍗歌浇 gdrv 鈥斺€?绯荤粺閲屽彧鍓╀竴娈垫病鏈夋ā鍧楄褰曘€佹病鏈夎澶囧悕鐨勫唴鏍镐唬鐮?3. BE 鐨勬ā鍧楀垪琛ㄦ壂鎻忕湅涓嶅埌瀹冿紱`\Device\...` 涔熸病鏈夋柊璁惧

浠ｄ环锛氬疄鐜板鏉傦紙PE 閲嶅畾浣嶃€佸鍏ヨ〃瑙ｆ瀽銆乣PsLoadedModuleList` 鎽橀摼锛夛紝涓斾竴鏃﹀啓閿欏氨鏄摑灞忋€?绛夎嚜绛捐繖鏉¤矾璺戦€氥€佺‘璁?IOCTL 閫昏緫娌￠棶棰樹箣鍚庯紝鍐嶅崌绾у埌鎵嬪姩鏄犲皠姣旇緝绋炽€?
## 绋嬪簭渚ф帴鍏ワ紙寰呭仛锛?
`mem/phys_mem` 閲屼細鏂板涓€涓悗绔?`Crsed`锛?- 鎵撳紑 `\\.\WinCacheMgr`
- `Read/Write` 鈫?`DeviceIoControl(0x801/0x802)`
- 浼樺厛绾ф帓鍦?gdrv 涔嬪墠

椹卞姩璺戦€氫箣鍓嶅厛涓嶅姞锛岄伩鍏嶇紪璇戝嚭涓€鍫嗙敤涓嶄笂鐨勪唬鐮併€?