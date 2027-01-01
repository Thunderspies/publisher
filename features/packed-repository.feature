Feature: Maintain a layered file repository
  Maintainers control when captured versions become available and when an
  exact version is retired. A repository keeps its own availability history.

  Scenario: Publish one batch and retire and restore an exact version
    Given I have captured a version in a new packed workspace repository
    Then consumers cannot read that exact version from the repository
    When I pack the pending versions
    Then the repository publishes a binary pack catalog
    And consumers can verify the exact captured version
    When I retire the exact packed version
    Then the repository lists the retired version with its fingerprint
    And consumers cannot read that exact version from the repository
    When I restore the exact packed version
    Then consumers can verify the exact captured version

  Scenario: Publish the same exact version in two different layouts
    Given I have captured a version in a new packed workspace repository
    When I pack the pending versions
    And I publish the captured version loose as "loose-layout"
    And I publish the captured version in a HOGG as "archive-layout"
    Then both layouts reference the same captured version

  Scenario: Promote a tested patch without changing its exact version
    Given I have captured a version in a new packed workspace repository
    When I pack the pending versions
    And I capture a work in progress revision of the same file
    And I pack the pending versions
    And I publish the captured version loose as "testing"
    Then consumers cannot read that exact version from the repository
    When I promote the tested revision
    Then consumers can verify the exact captured version
