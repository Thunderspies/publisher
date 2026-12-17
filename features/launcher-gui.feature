@gui
Feature: Play a channel from the desktop launcher
  Scenario: Show About on first launch and after a launcher update
    Given I have not opened the desktop launcher before
    Then About is due for launcher version "1.0.0"
    When the launcher shows About for version "1.0.0"
    Then About is skipped on reopening version "1.0.0"
    And About is due for launcher version "1.1.0"

  Scenario: Restore the default index when no subscriptions remain
    Given a desktop launcher with a default index and no saved options
    When I open the desktop launcher
    Then the default index supplies the stable channel
    When I remove the index and save a game folder
    And I open the desktop launcher
    Then the default index supplies the stable channel
    And the launcher uses the saved game folder

  Scenario: Discover the channels from ordered index subscriptions
    Given two desktop launcher indexes with an overlapping channel alias
    When I load the desktop launcher catalog
    Then the first index supplies the overlapping channel's name and icon
    And the other channel has its own row and a fallback icon
    And discovery has not downloaded a release snapshot

  Scenario: Scroll channel and index lists only when rows are clipped
    Given three rows in each desktop launcher list
    When both launcher lists have room for exactly three rows
    Then both launcher lists show all three rows without scrollbars
    When both launcher lists are shortened and scrolled
    Then both launcher lists have scrollbars and show their last row
    When both launcher lists have room for exactly three rows
    Then both launcher lists show all three rows without scrollbars

  Scenario: Update channels at one path and play the installed release offline
    Given two desktop launcher channels with playable releases
    When I save the desktop launcher options and update the first channel
    Then the first channel is installed and the game has not started
    And update progress increases against a fixed total until it is complete
    When I play the installed desktop launcher channel
    Then the game starts in the installation with the saved literal arguments
    When I update the other desktop launcher channel
    Then the other channel is installed at the same path
    When I reopen the desktop launcher while both indexes are unreachable
    And I play the installed desktop launcher channel
    Then the game starts in the installation with the saved literal arguments

  Scenario: Repair a damaged game from the desktop launcher
    Given two desktop launcher channels with playable releases
    When I save the desktop launcher options and update the first channel
    And I damage the installed game and repair the first channel
    Then the original game is restored without starting it

  @windows_registry
  Scenario Outline: Reuse a PIGG from Sweet Tea's configured folder
    Given Sweet Tea's configured game folder is <location>
    When I accept the Sweet Tea migration offer
    And the selected channel changes before migration can start
    And I update the channel with the saved migration choice
    Then the desktop launcher has installed the asset from the PIGG
    And the launcher no longer offers or uses Sweet Tea migration automatically

    Examples:
      | location                            |
      | separate from the new installation  |
      | shared with the new installation    |

  @windows_registry
  Scenario: Recheck for Sweet Tea files after dismissing the offer
    Given Sweet Tea's configured game folder is shared with the new installation
    When I skip Sweet Tea migration and choose not to be asked again
    Then the launcher no longer offers or uses Sweet Tea migration automatically
    And the desktop update cannot use the Sweet Tea PIGG without consent
    When I manually check and skip without suppressing the Sweet Tea offer
    Then the launcher offers Sweet Tea migration automatically again
    When I manually check for Sweet Tea files and accept the offer
    And I update the channel with the saved migration choice
    Then the desktop launcher has installed the asset from the PIGG

  Scenario: Discard an interrupted channel switch
    Given two desktop launcher channels with playable releases
    When I save the desktop launcher options and update the first channel
    And I interrupt the switch to the second channel before activation
    And I discard the pending desktop launcher update
    Then the pending switch is gone and the original files remain
    When I update the same desktop launcher channel
    Then the first channel is installed and the game has not started

  Scenario: Update a channel after its existing snapshot is amended
    Given two desktop launcher channels with playable releases
    When I save the desktop launcher options and update the first channel
    Then the first channel is installed and the game has not started
    When the first channel's snapshot changes its executable and launch setup
    And I update the same desktop launcher channel
    Then the installed channel keeps its release name and uses the revised content

  @retained_hogg
  Scenario: Switch between previously installed channels after an offline restart
    Given two desktop launcher channels with playable releases
    When I save the desktop launcher options and update the first channel
    And I update the other desktop launcher channel
    And I reopen the desktop launcher while both indexes are unreachable
    And I switch back to the first channel from the offline channel list
    And I play the installed desktop launcher channel
    Then the game starts in the installation with the saved literal arguments

  Scenario: Refresh a live selection when an index reassigns its channel
    Given two desktop launcher channels with playable releases
    When I save the desktop launcher options and update the first channel
    And the index changes the selected channel's location
    Then the desktop launcher requires a refresh before updating the channel

  @retained_hogg
  Scenario: Switch to an already listed channel after losing the connection
    Given two desktop launcher channels with playable releases
    When I save the desktop launcher options and update the first channel
    And I update the other desktop launcher channel
    And the subscriptions go offline before I update the first channel
    Then the first channel is installed and the game has not started
