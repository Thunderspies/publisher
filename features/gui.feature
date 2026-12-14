@gui
Feature: Curate releases from a read-only game source
  The desktop interface adds exact versions independently of release choices.
  Source browsing and publishing never create private state in the game tree.

  Scenario: A new workspace contains no repositories or release draft
    Given an empty GUI workspace with private workspace preferences
    Then the GUI workspace has no repository and no release draft
    And the Published releases tab is disabled
    When I restart the GUI using its remembered workspace
    Then the GUI workspace has no repository and no release draft
    And the Published releases tab is disabled

  Scenario: One workspace form creates a workspace and reopens its draft
    Given a GUI source directory
    When I choose the workspace with the Open or create form
    Then the GUI workspace has no repository and no release draft
    When I explicitly create an empty release draft
    And I choose the workspace with the Open or create form
    Then the empty release draft is present

  Scenario: Create named file repositories with optional initial files
    Given an empty GUI workspace with private workspace preferences
    And the game source has an asset and a loose executable
    When I create named file repo "private" without initial files using the wizard
    Then managed file repo "private" is active with 0 stored versions and no draft
    When I create named file repo "public" with initial files using the wizard
    Then managed file repo "public" is active with 2 stored versions and no draft
    And both exact versions are pending pack and the draft is empty
    And the GUI has not changed the game source

  Scenario: Destination groups move unique files and remove complete HOGGs
    Given a GUI session with a separate source and release workspace
    And the game source has an asset and a loose executable
    When I add those two explicit files through the GUI controller
    And I add HOGG "piggs/custom.hogg" through the draft controls
    Then the draft shows Loose files and both declared HOGGs
    When I select the stored asset and executable through destination pickers
    And I move the selected asset into HOGG "piggs/custom.hogg"
    Then the asset appears once in that HOGG and the executable stays loose
    When I remove that HOGG after reviewing its hidden member
    Then its selections are removed while stored versions remain

  Scenario: An explicitly empty draft survives restart and publication
    Given an empty GUI workspace with private workspace preferences
    When I explicitly create an empty release draft
    Then the empty release draft is present
    And the Published releases tab is disabled
    When I restart the GUI using its remembered workspace
    Then the empty release draft is present
    When I publish the GUI release "empty"
    Then the published empty release retains the empty draft
    And the Published releases tab is available

  Scenario: Reopen and update a published release
    Given a GUI session with private workspace preferences
    And the game source has an asset and a loose executable
    When I add those two explicit files through the GUI controller
    And I explicitly select those captured versions
    And I publish the GUI release "revisable"
    And I set the GUI channel "preview" to "revisable"
    And I add HOGG "piggs/unpublished.hogg" through the draft controls
    And I choose to edit the published GUI release "revisable"
    Then opening it requires confirming the replacement draft
    When I confirm opening that release for editing
    Then the published release is the current draft and baseline
    When I inspect the executable from the opened release
    Then the draft inspector shows the executable's file details
    When I restart the GUI using its remembered workspace
    And I add HOGG "piggs/revised.hogg" through the draft controls
    And I move the selected asset into HOGG "piggs/revised.hogg"
    And I open Published releases without selecting a release
    And I select published release "revisable"
    And I publish changes to the open release
    Then the same release serves the edited draft through its channel

  Scenario: Failed publication can repair stored output and retry its name
    Given a GUI session with a separate source and release workspace
    And the game source has an asset and a loose executable
    When I add those two explicit files through the GUI controller
    And I explicitly select those captured versions
    And I open the publish review for release "repaired"
    And I corrupt the selected executable payload
    And I verify and publish the reviewed release
    Then stored corruption prevents publication without consuming the name
    When I repair the selected executable payload
    And I verify and publish the reviewed release
    Then publication reports 2 checked versions and 0 unverified references

  Scenario: A changed draft refreshes review before another publication attempt
    Given a GUI session with a separate source and release workspace
    And the game source has an asset and a loose executable
    When I add those two explicit files through the GUI controller
    And I explicitly select those captured versions
    And I open the publish review for release "current"
    And another publisher removes the selected asset
    And I verify and publish the reviewed release
    Then the changed draft is reviewed again without publishing
    When I verify and publish the reviewed release
    Then the refreshed exact draft is published

  Scenario: Review native file selections before adding retained files
    Given a GUI session with a separate source and release workspace
    And the game source has an asset and a loose executable
    When I choose those two files in the native file picker
    Then the GUI reviews both files without storing versions
    When I remove the asset from the file review
    And I confirm the reviewed files
    Then only the reviewed executable is stored and the draft is empty
    And the GUI has not changed the game source

  Scenario: Review logical names and compression before a mixed capture
    Given a GUI session with a separate source and release workspace
    And source files for mixed capture policies
    When I choose the mixed files in the native file picker
    Then review suggests logical names and automatic storage policies
    When I review "data/plain.txt" with Never compression
    And I set the logical name for "data/loose.txt" to "data/loose.txt"
    And I review "data/loose.txt" with Never compression
    And I review "packed.txt" with Auto compression
    And I confirm the reviewed files
    Then each capture has its reviewed logical name and stored encoding
    And reviewed captures leave sources and the draft unchanged

  Scenario: Header policy changes retain both versions and the selected draft
    Given a GUI session with a separate source and release workspace
    And a valid texture source with a four-byte header
    When I choose the valid texture in the native file picker
    Then the reviewed header policy defaults to Auto
    When I confirm the reviewed files
    Then the stored texture retains its automatic four-byte header
    When I stage the texture in the draft file picker
    And I apply the draft file picker
    Then the header-bearing texture is selected for the draft
    When I choose the valid texture in the native file picker
    And I review "data/bin/header.texture" with Never header caching
    And I confirm the reviewed files
    Then both texture versions retain the same payload and logical bytes
    And the newest texture has no header while the draft retains the original

  Scenario: Add files, explicitly select versions, and publish a channel
    Given a GUI session with a separate source and release workspace
    And the game source has an asset and a loose executable
    When I add those two explicit files through the GUI controller
    Then both exact versions are available and the draft is empty
    And the GUI has not changed the game source
    When I explicitly select those captured versions
    And I set literal launch arguments including an empty argument
    And I publish the GUI release "mod001"
    Then the release contains the selected versions and literal arguments
    And publication reports 2 checked versions and 0 unverified references
    And no release channel has moved
    When I set the GUI channel "test" to "mod001"
    Then that channel points at the published GUI release

  Scenario: Create a channel and assign another published release
    Given a GUI session with a separate source and release workspace
    And the game source has an asset and a loose executable
    When I add those two explicit files through the GUI controller
    And I explicitly select those captured versions
    And I set literal launch arguments including an empty argument
    And I publish the GUI release "stable001"
    And I change and recapture the asset source
    And I select the stored asset and executable through destination pickers
    And I publish the GUI release "stable002"
    And I stage the original asset version as a replacement
    And I apply the draft file picker
    And I remember the current draft and published releases
    And I open Published releases at the minimum window size
    And I create channel "live" for "stable001" using the published controls
    Then the published channel "live" targets "stable001"
    When I assign channel "live" to "stable002" using its release dropdown
    Then the published channel "live" targets "stable002"
    And channel changes preserve the current draft and published releases
    And the remembered source bytes are unchanged

  Scenario: Inspect published contents inline while updating a channel
    Given a GUI session with private workspace preferences
    And the game source has an asset and a loose executable
    When I add those two explicit files through the GUI controller
    And I explicitly select those captured versions
    And I set literal launch arguments including an empty argument
    And I publish the GUI release "inspected"
    And I publish the GUI release "alternate"
    And I set the GUI channel "live" to "inspected"
    And I restart the GUI using its remembered workspace
    And I open Published releases without selecting a release
    Then Release contents waits for a release selection
    When I select published release "inspected"
    Then its files and launch settings are shown inline
    When I assign channel "live" to "alternate" using its release dropdown
    Then the published channel "live" targets "alternate"
    And Release contents still shows "inspected"

  Scenario: Author channel display metadata while keeping its release
    Given a GUI session with a separate source and release workspace
    And the game source has an asset and a loose executable
    When I add those two explicit files through the GUI controller
    And I explicitly select those captured versions
    And I publish the GUI release "stable001"
    And I open Published releases without selecting a release
    And I create channel "live" for "stable001" with a display name and icon
    Then the published channel "live" targets "stable001"
    When I add a remote description to the selected channel
    Then the published channel "live" targets "stable001"
    And the channel retains its display name, remote description, and icon

  Scenario: Restarting the GUI restores its last workspace and source
    Given a GUI session with private workspace preferences
    And the game source has an asset and a loose executable
    When I add those two explicit files through the GUI controller
    And I explicitly select those captured versions
    And I set literal launch arguments including an empty argument
    And I restart the GUI using its remembered workspace
    Then the remembered workspace restores its draft and launch settings
    And its configured repository inventory is available after restart
    And the GUI has not changed the game source

  Scenario: Recapturing a source does not change an exact draft selection
    Given a GUI session with a separate source and release workspace
    And the game source has an asset and a loose executable
    When I add those two explicit files through the GUI controller
    And I explicitly select those captured versions
    And I change and recapture the asset source
    And the game source disappears
    And I publish the GUI release "retained"
    Then the release retains the originally selected asset version

  Scenario: Retained repository versions are selected through the draft picker
    Given a GUI session with a separate source and release workspace
    And the game source has an asset and a loose executable
    When I add those two explicit files through the GUI controller
    And I change and recapture the asset source
    And I reopen the GUI workspace after removing its source files
    Then the GUI inventory keeps both asset versions and the executable
    When I inspect the latest asset in the read-only repository view
    Then repository inspection leaves the draft empty
    When I stage the stored asset for its HOGG destination
    Then the staged picker has not edited the empty draft
    When I apply the draft file picker
    And I select the stored executable in Loose files
    Then the draft uses the latest stored asset and executable
    When I stage the original asset version as a replacement
    Then the draft uses the latest stored asset and executable
    When I apply the draft file picker
    Then the draft uses the original asset and retains the executable

  Scenario: Selecting stored files retains unfamiliar inherited entries
    Given a GUI source directory and a downloaded base release file
    And the game source has an asset and a loose executable
    When I create a GUI workspace from that release file
    And I add those two explicit files through the GUI controller
    And I select the stored asset and executable through destination pickers
    Then the draft retains inherited entries absent from the catalog

  Scenario: Switching workspaces loads their configured repository inventory
    Given a GUI session with a separate source and release workspace
    And the game source has an asset and a loose executable
    When I add those two explicit files through the GUI controller
    And I switch to another GUI workspace with a different file repository
    Then the GUI shows only that repository's recorded versions
    When I reopen the first GUI workspace
    Then its original repository inventory is restored

  Scenario: Private and public repositories share one exact release draft
    Given a GUI session with a separate source and release workspace
    And the game source has an asset and a loose executable
    When I capture the executable privately and the asset publicly
    And I select the private executable and public asset
    Then both repository catalogs retain only their own captures
    When I reopen the GUI workspace with both repository connections
    Then the public repository and mixed exact draft are restored
    When I copy a release of the mixed draft
    Then the copied draft shows canonical file names from both repositories
    When I inspect the private executable from the grouped draft
    Then its metadata loads without switching the active repository

  Scenario: Import an external base without acquiring its file objects
    Given a GUI source directory and a downloaded base release file
    When I create a GUI workspace from that release file
    Then the imported exact selections and launch settings are retained
    And the file repository has no imported version metadata or objects
    And the draft shows full fingerprints for untracked files
    When the downloaded base release file is removed
    And I publish the GUI release "derived"
    Then the imported exact selections remain publishable
    And publication reports 0 checked versions and 2 unverified references

  Scenario Outline: Copy an external release and overlay repository files
    Given a GUI session with private workspace preferences
    And the game source has an asset and a loose executable
    When I add those two explicit files through the GUI controller
    And I explicitly select those captured versions
    And I set literal launch arguments including an empty argument
    And I publish the GUI release "previous"
    And I set the GUI channel "live" to "previous"
    And I remember the current workspace publication
    Given a downloaded base release independent of the current draft
    When I start a new release
    Then the new release wizard keeps the active workspace implicit
    When I paste the base release <location>
    And I continue to repository files
    Then the new release wizard keeps the active workspace implicit
    When I confirm replacing the current draft
    Then the local base retains unfamiliar entries and overlays latest versions
    And the copied draft keeps "Base Mod" launch settings
    And its published release and live channel are unchanged
    And its storage and remembered workspace context are unchanged
    And importing the new draft acquires no version metadata or objects
    And the remembered source bytes are unchanged

    Examples:
      | location  |
      | file path |
      | URL       |

  Scenario: Create the first draft without a replacement confirmation
    Given a GUI workspace with a connected repository and no draft
    And the game source has an asset and a loose executable
    When I add those two explicit files through the GUI controller
    And I start a new release
    And I copy release "" for the new draft
    And I continue to repository files
    And I create the new draft in the empty workspace
    Then the new draft adds the latest stored versions without a baseline

  Scenario Outline: Copy a completed release with an optional latest overlay
    Given a GUI session with private workspace preferences
    And the game source has an asset and a loose executable
    When I add those two explicit files through the GUI controller
    And I explicitly select those captured versions
    And I set literal launch arguments including an empty argument
    And I publish the GUI release "previous"
    And I set the GUI channel "live" to "previous"
    And I change and recapture the asset source
    And I remember the current workspace publication
    And I start a new release
    And I select "previous" from the workspace release dropdown
    And I continue to repository files
    And the latest repository overlay is <overlay>
    And I confirm replacing the current draft
    Then the completed release copy has the <version> asset version
    And the copied draft keeps "My Mod" launch settings
    And its published release and live channel are unchanged
    And its storage and remembered workspace context are unchanged
    And the remembered source bytes are unchanged

    Examples:
      | overlay  | version  |
      | enabled  | latest   |
      | disabled | original |

  Scenario: Start without a base and select the latest repository versions
    Given a GUI session with private workspace preferences
    And the game source has an asset and a loose executable
    When I add those two explicit files through the GUI controller
    And I explicitly select those captured versions
    And I set literal launch arguments including an empty argument
    And I publish the GUI release "previous"
    And I set the GUI channel "live" to "previous"
    And I remember the current workspace publication
    And I start a new release
    And I copy release "" for the new draft
    And I continue to repository files
    And I confirm replacing the current draft
    Then the new draft adds the latest stored versions without a baseline
    And its published release and live channel are unchanged
    And its storage and remembered workspace context are unchanged
    And the remembered source bytes are unchanged

  Scenario Outline: Invalid base files retain the current draft
    Given a GUI session with a separate source and release workspace
    And the game source has an asset and a loose executable
    When I add those two explicit files through the GUI controller
    And I explicitly select those captured versions
    And I try to replace the draft from a <input> base release file
    Then the rejected base import leaves the draft unchanged
    And the old GUI workspace and exact draft selections remain active

    Examples:
      | input     |
      | missing   |
      | malformed |
      | channel   |

  Scenario: Reject output locations inside the selected source
    Given a GUI source directory
    When I try to create a GUI workspace inside that source
    Then the GUI rejects the location before creating private state

  Scenario: Repeating an Add reuses inventory without selecting a release
    Given a GUI session with a separate source and release workspace
    And the game source has an asset and a loose executable
    When I add those two explicit files through the GUI controller
    And I add those two explicit files through the GUI controller
    Then repeated capture reuses its stored version rows
    And both exact versions are available and the draft is empty
    And the GUI has not changed the game source

  Scenario Outline: Failed workspace switches retain the current draft
    Given a GUI session with a separate source and release workspace
    And the game source has an asset and a loose executable
    When I add those two explicit files through the GUI controller
    And I explicitly select those captured versions
    And I try to <operation> another workspace with overlapping output
    Then the old GUI workspace and exact draft selections remain active

    Examples:
      | operation |
      | create    |
      | open      |

  Scenario: A batch cannot choose two versions of the same logical file
    Given a GUI session with a separate source and release workspace
    And the game source has an asset and a loose executable
    When I add those two explicit files through the GUI controller
    And I change and recapture the asset source
    And I try to select both stored asset versions in one batch
    Then the batch is rejected without changing the empty draft

  Scenario: Retry unfinished captures with their reviewed capture policies
    Given a GUI session with a separate source and release workspace
    And selected sources include a malformed texture between valid files
    When I add the files containing the malformed texture
    Then the operation records stored, failed, and unattempted files
    And failed and unattempted captures retain their reviewed policies
    When I repair the texture and retry the unfinished captures
    Then all three versions are stored and the draft remains empty
    And the earlier failed operation remains in activity history
