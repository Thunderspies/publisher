msi_table(_SummaryInformation [=[
PropertyId	Value
i2	l255
_SummaryInformation	PropertyId
1	1252
2	Installation Database
3	Sweet Tea
4	Publisher
7	@platform@;1033
9	{@package_code@}
14	500
15	10
19	2
]=])

msi_table(Property [=[
Property	Value
s72	l0
Property	Property
ProductName	Sweet Tea
ProductVersion	@version@
ProductLanguage	1033
Manufacturer	Publisher
ProductCode	{@product_code@}
UpgradeCode	{2C1C16DC-9A87-4A60-BCF3-D4025661F958}
SecureCustomProperties	OLDLAUNCHER;NEWERLAUNCHER;GAMEFOLDER
DefaultUIFont	GameFolderFont
LauncherAssetUrl	@launcher_asset_url@
LauncherSha256	@launcher_hash@
LauncherSize	@launcher_size@
]=])

msi_table(Directory [=[
Directory	Directory_Parent	DefaultDir
s72	S72	l255
Directory	Directory
TARGETDIR		SourceDir
LocalAppDataFolder	TARGETDIR	.
INSTALLFOLDER	LocalAppDataFolder	PUBL~1|Publisher Launcher
GAMEFOLDER	LocalAppDataFolder	PUBG~1|Publisher Games
ProgramMenuFolder	TARGETDIR	.
]=])

msi_table(Component [=[
Component	ComponentId	Directory_	Attributes	Condition	KeyPath
s72	S38	s72	i2	S255	S72
Component	Component
Launcher	{@component_code@}	INSTALLFOLDER	@component_attributes@		LauncherPath
]=])

msi_table(Feature [=[
Feature	Feature_Parent	Title	Description	Display	Level	Directory_	Attributes
s38	S38	L64	L255	I2	i2	S72	i2
Feature	Feature
Launcher		Sweet Tea		1	1		0
]=])

msi_table(FeatureComponents [=[
Feature_	Component_
s38	s72
FeatureComponents	Feature_	Component_
Launcher	Launcher
]=])

msi_table(File [=[
File	Component_	FileName	FileSize	Version	Language	Attributes	Sequence
s72	s72	l255	i4	S72	S20	I2	i2
File	File
Notices	Launcher	NOTICE~1.TXT|third-party-notices.txt	@notices_size@			0	1
]=])

msi_table(Media [=[
DiskId	LastSequence	DiskPrompt	Cabinet	VolumeLabel	Source
i2	i2	L64	S255	S32	S72
Media	DiskId
1	1		#payload.cab		@empty@
]=])

msi_table(CreateFolder [=[
Directory_	Component_
s72	s72
CreateFolder	Directory_	Component_
INSTALLFOLDER	Launcher
]=])

msi_table(MoveFile [=[
FileKey	Component_	SourceName	DestName	SourceFolder	DestFolder	Options
s72	s72	L255	L255	S72	s72	i2
MoveFile	FileKey
DownloadedLauncher	Launcher	publisher-launcher.download	launcher.exe	LauncherDownloadFolder	INSTALLFOLDER	0
]=])

msi_table(RemoveFile [=[
FileKey	Component_	FileName	DirProperty	InstallMode
s72	s72	L255	s72	i2
RemoveFile	FileKey
InstalledLauncher	Launcher	launcher.exe	INSTALLFOLDER	3
]=])

msi_table(Registry [=[
Registry	Root	Key	Name	Value	Component_
s72	i2	l255	L255	L0	s72
Registry	Registry
LauncherPath	1	Software\Publisher\Launcher	Path	[INSTALLFOLDER]launcher.exe	Launcher
GameDirectory	1	Software\Publisher\Launcher	GameDirectory	[GAMEFOLDER]	Launcher
]=])

msi_table(CustomAction [=[
Action	Type	Source	Target
s72	i2	S72	S255
CustomAction	Action
RestoreGameFolder	1	LauncherDownloader	RestoreGameFolder
DownloadLauncher	1	LauncherDownloader	DownloadLauncher
SetDiscardOnRollback	51	DiscardOnRollback	[LauncherDownloadFolder]
DiscardOnRollback	1345	LauncherDownloader	DiscardDownload
SetDiscardOnCommit	51	DiscardOnCommit	[LauncherDownloadFolder]
DiscardOnCommit	1601	LauncherDownloader	DiscardDownload
]=])

msi_table(Shortcut [=[
Shortcut	Directory_	Name	Component_	Target	Arguments	Description	Hotkey	Icon_	IconIndex	ShowCmd	WkDir
s72	s72	l128	s72	s72	S255	L255	I2	S72	I2	I2	S72
Shortcut	Shortcut
StartMenu	ProgramMenuFolder	SWEETT~1|Sweet Tea	Launcher	[INSTALLFOLDER]launcher.exe	--gui	Open Sweet Tea					INSTALLFOLDER
]=])

msi_table(Upgrade [=[
UpgradeCode	VersionMin	VersionMax	Language	Attributes	Remove	ActionProperty
s38	S20	S20	S255	i4	S255	s72
Upgrade	UpgradeCode	VersionMin	VersionMax	Language	Attributes
{2C1C16DC-9A87-4A60-BCF3-D4025661F958}		@version@		512		OLDLAUNCHER
{2C1C16DC-9A87-4A60-BCF3-D4025661F958}	@version@			2		NEWERLAUNCHER
]=])

msi_table(LaunchCondition [=[
Condition	Description
s255	l255
LaunchCondition	Condition
Installed OR NOT NEWERLAUNCHER	A newer version of Sweet Tea is already installed.
NOT RollbackDisabled	Sweet Tea Setup requires Windows Installer rollback.
]=])

msi_table(InstallExecuteSequence [=[
Action	Condition	Sequence
s72	S255	I2
InstallExecuteSequence	Action
FindRelatedProducts		25
LaunchConditions		100
RestoreGameFolder	NOT GAMEFOLDER	400
CostInitialize		800
FileCost		900
CostFinalize		1000
InstallValidate		1400
DownloadLauncher	$Launcher = 3	1450
InstallInitialize		1500
RemoveExistingProducts		1501
SetDiscardOnRollback	LauncherDownloadFolder	1502
DiscardOnRollback	LauncherDownloadFolder	1503
ProcessComponents		1600
UnpublishFeatures		1800
RemoveRegistryValues		2600
RemoveShortcuts		3200
RemoveFiles		3500
RemoveFolders		3600
CreateFolders		3700
MoveFiles	LauncherDownloadFolder	3800
InstallFiles		4000
CreateShortcuts		4500
WriteRegistryValues		5000
RegisterUser		6000
RegisterProduct		6100
PublishFeatures		6300
PublishProduct		6400
SetDiscardOnCommit	LauncherDownloadFolder	6500
DiscardOnCommit	LauncherDownloadFolder	6501
InstallFinalize		6600
]=])

msi_table(InstallUISequence [=[
Action	Condition	Sequence
s72	S255	I2
InstallUISequence	Action
FindRelatedProducts		25
LaunchConditions		100
RestoreGameFolder	NOT GAMEFOLDER	400
CostInitialize		800
FileCost		900
CostFinalize		1000
ChooseGameFolder	NOT Installed AND UILevel = 5	1200
ExecuteAction		1300
]=])

msi_table(Dialog [=[
Dialog	HCentering	VCentering	Width	Height	Attributes	Title	Control_First	Control_Default	Control_Cancel
s72	i2	i2	i2	i2	i4	L128	s50	S50	S50
Dialog	Dialog
ChooseGameFolder	50	50	360	218	3	Sweet Tea Setup	Path	Install	Cancel
]=])

msi_table(TextStyle [=[
TextStyle	FaceName	Size	Color	StyleBits
s72	l32	i2	I4	I2
TextStyle	TextStyle
GameFolderFont	Segoe UI	9	@empty@	@empty@
]=])

msi_table(Control [=[
Dialog_	Control	Type	X	Y	Width	Height	Attributes	Property	Text	Control_Next	Help
s72	s50	s20	i2	i2	i2	i2	I4	S50	L0	S50	L50
Control	Dialog_	Control
ChooseGameFolder	Prompt	Text	12	12	336	18	3		Choose where Sweet Tea downloads and installs game files.		@empty@
ChooseGameFolder	Path	PathEdit	12	35	336	18	3	GAMEFOLDER		Drive	@empty@
ChooseGameFolder	Drive	DirectoryCombo	12	60	336	80	3	GAMEFOLDER		Folders	@empty@
ChooseGameFolder	Folders	DirectoryList	12	82	336	97	3	GAMEFOLDER		Install	@empty@
ChooseGameFolder	Install	PushButton	232	190	55	17	3		&Install	Cancel	@empty@
ChooseGameFolder	Cancel	PushButton	293	190	55	17	3		Cancel	Path	@empty@
]=])

msi_table(ControlEvent [=[
Dialog_	Control_	Event	Argument	Condition	Ordering
s72	s50	s50	l255	S255	I2
ControlEvent	Dialog_	Control_	Event	Argument	Condition
ChooseGameFolder	Install	SetTargetPath	GAMEFOLDER	1	1
ChooseGameFolder	Install	EndDialog	Return	1	2
ChooseGameFolder	Cancel	EndDialog	Exit	1	1
]=])
