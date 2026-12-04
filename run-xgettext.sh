xgettext \
	--package-name=fcitx5-aichewing \
	--package-version=2.4 \
	--copyright-holder=OpenVanilla \
	--c++ \
	--from-code=UTF-8 \
	-k_ \
	-kN_ \
	-o po/fcitx5-aichewing.pot \
	src/McBopomofo.cpp src/McBopomofo.h src/DictionaryService.cpp

xgettext \
	--package-name=fcitx5-aichewing \
	--language=Desktop \
	-k \
	--keyword=Name \
	--keyword=GenericName \
	--keyword=Comment \
	--keyword=Keywords \
	-j \
	-o po/fcitx5-aichewing.pot \
	src/aichewing.conf.in.in src/aichewing-addon.conf.in.in

xgettext \
	--package-name=fcitx5-aichewing \
	--copyright-holder=OpenVanilla \
	-j \
	-o po/fcitx5-aichewing.pot \
	org.fcitx.Fcitx5.Addon.AIChewing.metainfo.xml.in

## To re-generate the po files from scratch:
# msginit -l zh_TW.UTF-8 --no-translator -o po/zh_TW.po -i po/fcitx5-aichewing.pot

msgmerge --update po/en.po po/fcitx5-aichewing.pot
msgmerge --update po/zh_TW.po po/fcitx5-aichewing.pot
