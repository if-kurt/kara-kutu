@echo off
REM Kara Kutu Yedek Router (KaraKutu-Yedek) Windows Wi-Fi Profili Kurulumu
REM Kullanim: KaraKutu-Yedek.xml icindeki PAROLA_BURAYA alanini cihaz ekranindan (Modem modu -> Ag bilgisi -> Goster) aldiginiz parolayla degistirin.
netsh wlan add profile filename="%~dp0KaraKutu-Yedek.xml" user=all
REM Birincil ag oncelikli kalsin (KaraKutu-Yedek alt sirada; ana ag gidince otomatik buna gecer):
netsh wlan set profileorder name="KaraKutu-Yedek" interface="Wi-Fi" priority=99
echo Profil eklendi. Birincil ag gelince eski aga doner.
pause
